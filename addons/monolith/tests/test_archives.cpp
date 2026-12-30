// SPDX-License-Identifier: GPL-3.0-or-later
// Mods in Monolith Soft's archives (nxrt_monolith), on archives made up here.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <system_error>
#include <vector>

#include "../src/wismt_patch.h"
#include "nxrt/config.h"
#include "nxrt/monolith/archives.h"
#include "services/fs_romfs.h"
#include "test_framework.h"

NXTEST_GROUP(addon_monolith)

namespace {
using nxrt::services::fs::RomfsImage;

std::vector<uint8_t> pattern(size_t n, uint32_t seed) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; i++) v[i] = static_cast<uint8_t>(i * 131u + seed * 17u + (i >> 9) * 7u);
    return v;
}
std::filesystem::path long_path(const std::filesystem::path& p) { return p; }
std::string utf8(const std::filesystem::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
struct TempTree {
    std::filesystem::path root;
    TempTree() {
        static int seq = 0;
        root = std::filesystem::temp_directory_path() / (nxtest::own_name("nxrt_monolith") + "_" + std::to_string(++seq));
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        std::filesystem::create_directories(root, ec);
    }
    ~TempTree() {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
};
bool build_from(const std::filesystem::path& dir, RomfsImage& img) {
    std::string err;
    if (img.build(utf8(dir), &err)) return true;
    std::printf("    build failed: %s\n", err.c_str());
    return false;
}
}  // namespace

namespace {
std::vector<uint8_t> make_xbc1(const char* name, uint32_t unc, uint32_t comp, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> out(0x30 + payload.size(), 0);
    auto put32 = [&](size_t o, uint32_t v) { for (int i = 0; i < 4; i++) out[o + i] = static_cast<uint8_t>(v >> (8 * i)); };
    std::memcpy(out.data(), "xbc1", 4);
    put32(0x04, 1);
    put32(0x08, unc);
    put32(0x0C, comp);
    put32(0x10, 0x12345678u);
    const size_t n = std::min<size_t>(std::strlen(name), 27);
    std::memcpy(out.data() + 0x14, name, n);
    std::memcpy(out.data() + 0x30, payload.data(), payload.size());
    return out;
}
}  // namespace

NXTEST(a_ready_made_record_and_appended_data) {
    TempTree t;
    const auto rom = t.root / "romfs";
    const auto mods = t.root / "mods";
    const auto m2mod = mods / "M2Test";
    std::error_code ec;
    std::filesystem::create_directories(rom, ec);
    std::filesystem::create_directories(m2mod / "romfs", ec);
    std::filesystem::create_directories(m2mod / ".ard", ec);

    // Host bf2.ard: record 0 ("font_binary2.txt", 48+64 bytes) followed by record 1 ("other.dat", 48+64 bytes).
    std::vector<uint8_t> rec0_van = make_xbc1("font_binary2.txt", 200, 64, pattern(64, 10));
    std::vector<uint8_t> rec1_van = make_xbc1("other.dat", 120, 64, pattern(64, 20));
    std::vector<uint8_t> ard_van = rec0_van;
    ard_van.insert(ard_van.end(), rec1_van.begin(), rec1_van.end());
    { std::ofstream(long_path(rom / "bf2.ard"), std::ios::binary).write(reinterpret_cast<const char*>(ard_van.data()), ard_van.size()); }

    // M2 override (.rec) + M2b tail (append.bin).
    std::vector<uint8_t> rec0_mod = make_xbc1("font_binary2.txt", 300, 64, pattern(64, 99));
    std::vector<uint8_t> tail_mod = make_xbc1("big_tex.dds", 500, 80, pattern(80, 77));
    { std::ofstream(long_path(m2mod / ".ard" / "font_binary2.txt.rec"), std::ios::binary).write(reinterpret_cast<const char*>(rec0_mod.data()), rec0_mod.size()); }
    { std::ofstream(long_path(m2mod / ".ard" / "append.bin"), std::ios::binary).write(reinterpret_cast<const char*>(tail_mod.data()), tail_mod.size()); }

    struct ConfigGuard {
        ~ConfigGuard() { nxrt::config_clear(); }
    } cg;
    nxrt::config_set("fs", "romfs", utf8(rom).c_str());
    nxrt::config_set("fs", "mods", utf8(mods).c_str());

    nxrt::monolith::install_archives();
    RomfsImage img;
    REQUIRE(build_from(rom, img));

    uint64_t ard_off = 0, ard_sz = 0;
    REQUIRE(img.file_extent("/bf2.ard", &ard_off, &ard_sz));
    CHECK_EQ(ard_sz, ard_van.size() + tail_mod.size());

    // Vanilla record 1 (< ard_real_size) must still be readable when append.bin is present.
    std::vector<uint8_t> got_rec1(rec1_van.size());
    REQUIRE(img.read(ard_off + rec0_van.size(), got_rec1.data(), got_rec1.size()));
    CHECK(got_rec1 == rec1_van);

    // M2 .rec: header read + split multi-chunk payload reads must all come from the .rec file.
    std::vector<uint8_t> got_hdr(0x30), got_p1(32), got_p2(32);
    REQUIRE(img.read(ard_off, got_hdr.data(), 0x30));
    REQUIRE(img.read(ard_off + 0x30, got_p1.data(), 32));
    REQUIRE(img.read(ard_off + 0x30 + 32, got_p2.data(), 32));
    std::vector<uint8_t> got_rec0 = got_hdr;
    got_rec0.insert(got_rec0.end(), got_p1.begin(), got_p1.end());
    got_rec0.insert(got_rec0.end(), got_p2.begin(), got_p2.end());
    CHECK(got_rec0 == rec0_mod);

    // M2b append.bin: direct tail read + read spanning the real/tail boundary.
    std::vector<uint8_t> got_tail(tail_mod.size());
    REQUIRE(img.read(ard_off + ard_van.size(), got_tail.data(), got_tail.size()));
    CHECK(got_tail == tail_mod);

    std::vector<uint8_t> got_span(rec1_van.size() + tail_mod.size());
    REQUIRE(img.read(ard_off + rec0_van.size(), got_span.data(), got_span.size()));
    std::vector<uint8_t> want_span = rec1_van;
    want_span.insert(want_span.end(), tail_mod.begin(), tail_mod.end());
    CHECK(got_span == want_span);
}

NXTEST(two_mods_with_their_own_index_are_merged) {
    auto make_arh = [](uint64_t off0, uint32_t c0, uint32_t u0, uint64_t off1, uint32_t c1, uint32_t u1) {
        std::vector<uint8_t> b(0x30 + 2 * 24, 0);
        auto put32 = [&](size_t o, uint32_t v) { for (int i = 0; i < 4; i++) b[o + i] = static_cast<uint8_t>(v >> (8 * i)); };
        auto put64 = [&](size_t o, uint64_t v) { put32(o, static_cast<uint32_t>(v)); put32(o + 4, static_cast<uint32_t>(v >> 32)); };
        std::memcpy(b.data(), "arh1", 4);
        put32(0x1C, 0x30);
        put32(0x20, 2);
        put64(0x30, off0); put32(0x38, c0); put32(0x3C, u0);
        put64(0x48, off1); put32(0x50, c1); put32(0x54, u1);
        return b;
    };
    auto get64 = [](const uint8_t* p) -> uint64_t {
        uint64_t v = 0;
        for (int i = 0; i < 8; i++) v |= uint64_t(p[i]) << (8 * i);
        return v;
    };
    auto get32 = [](const uint8_t* p) -> uint32_t {
        return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
    };

    TempTree t;
    const auto rom = t.root / "romfs";
    const auto mods = t.root / "mods";
    const auto m_low = mods / "ModLow";
    const auto m_high = mods / "ModHigh";
    std::error_code ec;
    std::filesystem::create_directories(rom, ec);
    std::filesystem::create_directories(m_low / "romfs", ec);
    std::filesystem::create_directories(m_low / ".ard", ec);
    std::filesystem::create_directories(m_high / "romfs", ec);
    std::filesystem::create_directories(m_high / ".ard", ec);

    std::vector<uint8_t> ard_van = pattern(128, 5);
    std::vector<uint8_t> arh_van = make_arh(0, 10, 20, 64, 10, 20);
    { std::ofstream(long_path(rom / "bf2.ard"), std::ios::binary).write(reinterpret_cast<const char*>(ard_van.data()), ard_van.size()); }
    { std::ofstream(long_path(rom / "bf2.arh"), std::ios::binary).write(reinterpret_cast<const char*>(arh_van.data()), arh_van.size()); }

    // ModLow alters entry 0 to appended offset 128 (+0 in ModLow tail).
    std::vector<uint8_t> tail_low = pattern(96, 33);
    std::vector<uint8_t> arh_low = make_arh(128, 48, 90, 64, 10, 20);
    { std::ofstream(long_path(m_low / ".ard" / "append.bin"), std::ios::binary).write(reinterpret_cast<const char*>(tail_low.data()), tail_low.size()); }
    { std::ofstream(long_path(m_low / "romfs" / "bf2.arh"), std::ios::binary).write(reinterpret_cast<const char*>(arh_low.data()), arh_low.size()); }

    // ModHigh alters entry 1 to appended offset 128 (+0 in ModHigh tail); must relocate to 128 + 96 = 224.
    std::vector<uint8_t> tail_high = pattern(80, 77);
    std::vector<uint8_t> arh_high = make_arh(0, 10, 20, 128, 32, 70);
    { std::ofstream(long_path(m_high / ".ard" / "append.bin"), std::ios::binary).write(reinterpret_cast<const char*>(tail_high.data()), tail_high.size()); }
    { std::ofstream(long_path(m_high / "romfs" / "bf2.arh"), std::ios::binary).write(reinterpret_cast<const char*>(arh_high.data()), arh_high.size()); }

    struct ConfigGuard {
        ~ConfigGuard() { nxrt::config_clear(); }
    } cg;
    nxrt::config_set("fs", "romfs", utf8(rom).c_str());
    nxrt::config_set("fs", "mods", utf8(mods).c_str());
    nxrt::config_set("mods", "order", "ModHigh, ModLow");

    nxrt::monolith::install_archives();
    RomfsImage img;
    REQUIRE(build_from(rom, img));

    uint64_t ard_off = 0, ard_sz = 0, arh_off = 0, arh_sz = 0;
    REQUIRE(img.file_extent("/bf2.ard", &ard_off, &ard_sz));
    REQUIRE(img.file_extent("/bf2.arh", &arh_off, &arh_sz));
    CHECK_EQ(ard_sz, ard_van.size() + tail_low.size() + tail_high.size());
    CHECK_EQ(arh_sz, arh_van.size());

    // Multi-slice tail read spanning vanilla -> ModLow -> ModHigh in one read.
    std::vector<uint8_t> got_all(ard_sz);
    REQUIRE(img.read(ard_off, got_all.data(), got_all.size()));
    std::vector<uint8_t> want_all = ard_van;
    want_all.insert(want_all.end(), tail_low.begin(), tail_low.end());
    want_all.insert(want_all.end(), tail_high.begin(), tail_high.end());
    CHECK(got_all == want_all);

    // Composed bf2.arh keeps ModLow's entry 0 at 128 and relocates ModHigh's entry 1 to 224.
    std::vector<uint8_t> got_arh(arh_sz);
    REQUIRE(img.read(arh_off, got_arh.data(), got_arh.size()));
    CHECK_EQ(get64(got_arh.data() + 0x30), 128ull);
    CHECK_EQ(get32(got_arh.data() + 0x38), 48u);
    CHECK_EQ(get64(got_arh.data() + 0x48), 128ull + tail_low.size());
    CHECK_EQ(get32(got_arh.data() + 0x50), 32u);
}

NXTEST(bytes_of_an_archive_are_replaced_in_place) {
    TempTree t;
    const auto rom = t.root / "romfs", mods = t.root / "mods";
    std::filesystem::create_directories(rom);
    std::filesystem::create_directories(mods / "Patch" / "romfs");
    std::filesystem::create_directories(mods / "Patch" / ".ard" / "sts");
    const std::vector<uint8_t> was = pattern(256, 3), now = pattern(16, 200);
    std::ofstream(rom / "sts.ard", std::ios::binary).write(reinterpret_cast<const char*>(was.data()), was.size());
    std::ofstream(mods / "Patch" / ".ard" / "sts" / "40.bin", std::ios::binary).write(reinterpret_cast<const char*>(now.data()), now.size());
    std::ofstream(mods / "Patch" / ".ard" / "sts" / "f8.bin", std::ios::binary).write(reinterpret_cast<const char*>(now.data()), now.size());   // runs past the end
    struct ConfigGuard {
        ~ConfigGuard() { nxrt::config_clear(); }
    } cg;
    nxrt::config_set("fs", "romfs", utf8(rom).c_str());
    nxrt::config_set("fs", "mods", utf8(mods).c_str());
    nxrt::monolith::install_archives();
    RomfsImage img;
    REQUIRE(build_from(rom, img));
    uint64_t off = 0, size = 0;
    REQUIRE(img.file_extent("/sts.ard", &off, &size));
    CHECK_EQ(size, was.size());
    std::vector<uint8_t> want = was, got(was.size()), part(8);
    std::copy(now.begin(), now.end(), want.begin() + 0x40);
    REQUIRE(img.read(off, got.data(), got.size()));
    CHECK(got == want);
    REQUIRE(img.read(off + 0x4C, part.data(), part.size()));    // half in, half out
    CHECK(std::equal(part.begin(), part.end(), want.begin() + 0x4C));
}

// ---- models ------------------------------------------------------------------------------------------------------------------------------
namespace {
using Bytes = std::vector<uint8_t>;
using nxrt::monolith::parse_drsm_header;
using nxrt::monolith::transplant_wismt_shaders;

void w32(Bytes& b, size_t at, uint32_t v) { for (int i = 0; i < 4; i++) b[at + i] = static_cast<uint8_t>(v >> (8 * i)); }
uint32_t r32(const Bytes& b, size_t at) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) v |= uint32_t(b[at + i]) << (8 * i);
    return v;
}
void append(Bytes& to, const Bytes& what) { to.insert(to.end(), what.begin(), what.end()); }
void write(const std::filesystem::path& p, const Bytes& b) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

// `raw` in an xbc1 record, not compressed (one stored block), padded to 16 bytes.
Bytes stored(const Bytes& raw) {
    Bytes z{0x78, 0x01, 0x01, uint8_t(raw.size()), uint8_t(raw.size() >> 8), uint8_t(~raw.size()), uint8_t(~raw.size() >> 8)};
    append(z, raw);
    uint32_t a = 1, b = 0;
    for (uint8_t c : raw) a = (a + c) % 65521, b = (b + a) % 65521;
    for (uint32_t v : {b >> 8, b, a >> 8, a}) z.push_back(static_cast<uint8_t>(v));
    Bytes out = make_xbc1("model", static_cast<uint32_t>(raw.size()), static_cast<uint32_t>(z.size()), z);
    out.resize((out.size() + 15) & ~size_t{15});
    return out;
}

// Shader programs that declare the given names; `order` is the order they lie in the pool.
Bytes spch(const std::vector<std::string>& programs, std::vector<size_t> order = {}) {
    if (order.empty()) for (size_t i = 0; i < programs.size(); i++) order.push_back(i);
    const uint32_t table = 0x30, base = table + 8 * static_cast<uint32_t>(programs.size());
    Bytes out(base, 0), pool;
    for (size_t i : order) {
        w32(out, table + 8 * i, static_cast<uint32_t>(pool.size()));
        for (char c : programs[i]) pool.push_back(static_cast<uint8_t>(c));
        pool.resize((pool.size() + 16) & ~size_t{15});
    }
    std::memcpy(out.data(), "HCPS", 4);
    w32(out, 0x08, table);
    w32(out, 0x0C, static_cast<uint32_t>(programs.size()));
    w32(out, 0x18, base);
    w32(out, 0x1C, static_cast<uint32_t>(pool.size()));
    append(out, pool);
    return out;
}

constexpr uint32_t kStreamHeader = 0x10, kStreamHeaderSize = 0x54;
// A .wismt with the shaders in stream 0 and `rest` as stream 1.
Bytes wismt(bool switch2, const Bytes& shaders, const Bytes& rest) {
    const Bytes s0 = stored(shaders);
    Bytes out(0x70, 0);
    std::memcpy(out.data(), "DRSM", 4);
    w32(out, 0x04, 10001);
    w32(out, 0x0C, kStreamHeader);
    auto sh = [&](size_t at, uint32_t v) { w32(out, kStreamHeader + at, v); };
    sh(0x00, 0x1001), sh(0x04, switch2 ? 0x30 : 0), sh(0x08, 1), sh(0x0C, 0x28), sh(0x10, 2), sh(0x14, 0x3C);
    sh(0x2C, static_cast<uint32_t>(shaders.size()));                                                            // entry 0: the shaders
    sh(0x3C, static_cast<uint32_t>(s0.size())), sh(0x40, static_cast<uint32_t>(shaders.size())), sh(0x44, 0x70);     // stream 0
    sh(0x48, static_cast<uint32_t>(rest.size())), sh(0x4C, static_cast<uint32_t>(rest.size())), sh(0x50, static_cast<uint32_t>(0x70 + s0.size()));
    append(out, s0);
    append(out, rest);
    return out;
}
// A .wimdo with its copy of that file's stream header.
Bytes wimdo(const Bytes& of) {
    Bytes out(0x40, 0);
    std::memcpy(out.data(), "DMXM", 4);
    w32(out, 0x24, 0x40);
    out.insert(out.end(), of.begin() + kStreamHeader, of.begin() + kStreamHeader + kStreamHeaderSize);
    return out;
}
bool is_switch2(const Bytes& w) { return w.size() > 0x18 && (r32(w, kStreamHeader + 4) & 0x30) != 0; }
bool in_step(const Bytes& wismt_file, const Bytes& wimdo_file) {
    return wimdo_file.size() == 0x40 + kStreamHeaderSize && std::equal(wimdo_file.begin() + 0x40, wimdo_file.end(), wismt_file.begin() + kStreamHeader);
}

struct Entry { uint64_t off = 0; uint32_t size = 0; };
// An 'arh1' index of raw entries: every character of a shared start is a node, the rest of a name is a string.
Bytes make_index(const std::map<std::string, Entry>& files) {
    std::vector<std::pair<int32_t, int32_t>> trie(256);
    Bytes strings(2, 0), entries;
    std::map<std::string, uint32_t> number;
    for (const auto& [name, e] : files) {
        number.emplace(name, static_cast<uint32_t>(number.size()));
        Bytes b(24, 0);
        w32(b, 0, static_cast<uint32_t>(e.off)), w32(b, 8, e.size), w32(b, 12, e.size);
        append(entries, b);
    }
    std::function<void(size_t, const std::string&)> fill = [&](size_t node, const std::string& start) {
        std::vector<std::string> under;
        for (const auto& [name, e] : files) if (name.starts_with(start)) under.push_back(name);
        if (under.size() == 1) {
            trie[node].first = static_cast<int32_t>(strings.size()) - 1;
            for (char c : under[0].substr(start.size())) strings.push_back(static_cast<uint8_t>(c));
            strings.push_back(0);
            Bytes n(4, 0);
            w32(n, 0, number[under[0]]);
            append(strings, n);
            return;
        }
        const size_t block = trie.size();
        trie.resize(block + 256);
        trie[node].first = -static_cast<int32_t>(block) - 1;
        std::string next;
        for (const std::string& name : under) if (next.find(name[start.size()]) == std::string::npos) next += name[start.size()];
        for (char c : next) {
            trie[block + static_cast<uint8_t>(c)].second = -static_cast<int32_t>(node) - 1;
            fill(block + static_cast<uint8_t>(c), start + c);
        }
    };
    fill(0, "");
    Bytes nodes(trie.size() * 8, 0);
    for (size_t i = 0; i < trie.size(); i++) w32(nodes, i * 8, static_cast<uint32_t>(trie[i].first)), w32(nodes, i * 8 + 4, static_cast<uint32_t>(trie[i].second));
    strings.resize((strings.size() + 3) & ~size_t{3});
    auto scramble = [](Bytes& b, uint32_t key) { for (size_t i = 0; i < b.size(); i++) b[i] ^= static_cast<uint8_t>(key >> (8 * (i & 3))); };
    scramble(strings, 0x0C0CACACu ^ 0xFFFFFFFFu);
    scramble(nodes, 0x0C0CACACu);
    Bytes out(0x28, 0);
    std::memcpy(out.data(), "arh1", 4);
    w32(out, 0x0C, 0x28), w32(out, 0x10, static_cast<uint32_t>(strings.size()));
    append(out, strings);
    w32(out, 0x14, static_cast<uint32_t>(out.size())), w32(out, 0x18, static_cast<uint32_t>(nodes.size()));
    append(out, nodes);
    w32(out, 0x1C, static_cast<uint32_t>(out.size())), w32(out, 0x20, static_cast<uint32_t>(files.size()));
    append(out, entries);
    return out;
}

// A game with a small archive, a mods folder beside it, and the current folder (where converted files go) in the same temporary place.
struct ModelGame {
    TempTree t;
    std::filesystem::path was = std::filesystem::current_path(), rom = t.root / "romfs", mods = t.root / "mods", wardrobe = t.root / "wardrobe";
    std::map<std::string, Entry> index;
    Bytes ard;
    Bytes stock_wismt = wismt(true, spch({"gMatCol", "gMatSkin"}), pattern(48, 1));
    Bytes mod_wismt = wismt(false, spch({"gMatCol", "gMatSkin"}), pattern(64, 2));
    Bytes mod_wimdo = wimdo(mod_wismt);
    RomfsImage img;

    ModelGame() {
        add("model/bl/bl000101.arc", pattern(40, 9));
        add("model/bl/bl000101.wimdo", wimdo(stock_wismt));
        add("model/bl/bl000101.wismt", stock_wismt);
        write(rom / "bf2.ard", ard);
        write(rom / "bf2.arh", make_index(index));
        std::filesystem::create_directories(mods);
        std::filesystem::current_path(t.root);
        nxrt::config_set("fs", "romfs", utf8(rom).c_str());
        nxrt::config_set("fs", "mods", utf8(mods).c_str());
        nxrt::monolith::install_archives();
    }
    ~ModelGame() {
        nxrt::config_clear();
        std::filesystem::current_path(was);
    }
    void add(const std::string& name, const Bytes& data) {
        index[name] = {ard.size(), static_cast<uint32_t>(data.size())};
        append(ard, data);
    }
    Bytes file(const std::string& path) {
        uint64_t off = 0, size = 0;
        if (!img.file_extent(path, &off, &size)) return {};
        Bytes b(size);
        return img.read(off, b.data(), size) ? b : Bytes{};
    }
    // What the game gets for a name in the archive, going by the index it is served.
    Bytes entry(const std::string& name) {
        const Bytes arh = file("/bf2.arh"), all = file("/bf2.ard");
        const size_t at = r32(arh, 0x1C) + 24 * static_cast<size_t>(std::distance(index.begin(), index.find(name)));
        const uint32_t off = r32(arh, at), size = r32(arh, at + 8);
        if (uint64_t{off} + size > all.size()) return {};
        return Bytes(all.begin() + off, all.begin() + off + size);
    }
};
}  // namespace

NXTEST(without_mods_the_archive_is_as_it_was) {
    ModelGame g;
    REQUIRE(build_from(g.rom, g.img));
    CHECK(g.file("/bf2.ard") == g.ard);
    CHECK(g.file("/bf2.arh") == make_index(g.index));
    CHECK(g.entry("model/bl/bl000101.wismt") == g.stock_wismt);
    CHECK(!std::filesystem::exists(g.t.root / ".ns2_wismt_cache"));
}

NXTEST(a_converted_model_and_its_description_agree) {
    ModelGame g;
    write(g.mods / "Model/romfs/model/bl/bl000101.wismt", g.mod_wismt);
    write(g.mods / "Model/romfs/model/bl/bl000101.wimdo", g.mod_wimdo);
    REQUIRE(build_from(g.rom, g.img));
    const Bytes model = g.entry("model/bl/bl000101.wismt");
    CHECK(is_switch2(model));
    CHECK(in_step(model, g.entry("model/bl/bl000101.wimdo")));
    CHECK(std::equal(g.ard.begin(), g.ard.end(), g.file("/bf2.ard").begin()));
}

NXTEST(shaders_come_from_the_shipped_archive_when_a_mod_brings_an_index) {
    ModelGame g;
    // One mod moves the model into its own data, a second one replaces it with plain files, a third adds a costume of the same character.
    auto moved = g.index;
    const Bytes own = pattern(96, 50);
    moved["model/bl/bl000101.wismt"] = {g.ard.size(), 96};
    moved["model/bl/bl000101.arc"] = {g.ard.size(), 40};
    write(g.mods / "Index/romfs/bf2.arh", make_index(moved));
    write(g.mods / "Index/.ard/append.bin", own);
    write(g.mods / "Model/romfs/model/bl/bl000101.wismt", g.mod_wismt);
    write(g.mods / "Slot/romfs/model/bl/bl170101.wismt", g.mod_wismt);
    write(g.wardrobe / "Costume/bl000101.wimdo", g.mod_wimdo);
    write(g.wardrobe / "Costume/bl000101.wismt", g.mod_wismt);
    REQUIRE(build_from(g.rom, g.img));
    CHECK(is_switch2(g.entry("model/bl/bl000101.wismt")));
    CHECK(is_switch2(g.file("/model/bl/bl170101.wismt")));
    CHECK(is_switch2(g.file("/model/bl/bl150101.wismt")));
    CHECK(in_step(g.file("/model/bl/bl150101.wismt"), g.file("/model/bl/bl150101.wimdo")));
    CHECK(g.file("/model/bl/bl150101.arc") == pattern(40, 9));
    CHECK(g.entry("model/bl/bl000101.arc") == Bytes(own.begin(), own.begin() + 40));       // the other mod's own change stays
}

NXTEST(a_drop_in_costume_leaves_a_taken_slot_alone) {
    ModelGame g;
    write(g.mods / "Slot/romfs/model/bl/BL150101.wimdo", pattern(80, 7));
    write(g.wardrobe / "Costume/bl000101.wimdo", g.mod_wimdo);
    write(g.wardrobe / "Costume/bl000101.wismt", g.mod_wismt);
    REQUIRE(build_from(g.rom, g.img));
    CHECK(g.file("/model/bl/BL150101.wimdo") == pattern(80, 7));
    CHECK(g.file("/model/bl/bl150101.wismt").empty());
    CHECK(is_switch2(g.file("/model/bl/bl160101.wismt")));
}

NXTEST(a_model_stays_as_it_is_when_its_description_cannot_be_updated) {
    ModelGame g;
    Bytes other = g.mod_wimdo;
    w32(other, 0x48, 7);                        // describes another number of entries
    Bytes none = g.mod_wimdo;
    w32(none, 0x24, 0);                         // holds no copy of the header
    write(g.mods / "Slot/romfs/model/bl/bl170101.wismt", g.mod_wismt);
    write(g.mods / "Slot/romfs/model/bl/bl170101.wimdo", other);
    write(g.mods / "Slot/romfs/model/bl/bl180101.wismt", g.mod_wismt);
    write(g.mods / "Slot/romfs/model/bl/bl180101.wimdo", g.mod_wimdo);
    write(g.mods / "Slot/romfs/model/bl/bl190101.wismt", g.mod_wismt);
    write(g.mods / "Slot/romfs/model/bl/bl190101.wimdo", none);
    Bytes damaged = g.mod_wismt;
    w32(damaged, 0x0C, 0xFFFFFFF8u);
    write(g.mods / "Slot/romfs/model/bl/bl210101.wismt", damaged);
    write(g.wardrobe / "Costume/bl000101.wimdo", other);
    write(g.wardrobe / "Costume/bl000101.wismt", g.mod_wismt);
    REQUIRE(build_from(g.rom, g.img));
    CHECK(g.file("/model/bl/bl170101.wismt") == g.mod_wismt);
    CHECK(g.file("/model/bl/bl170101.wimdo") == other);
    CHECK(is_switch2(g.file("/model/bl/bl180101.wismt")));
    CHECK(in_step(g.file("/model/bl/bl180101.wismt"), g.file("/model/bl/bl180101.wimdo")));
    CHECK(is_switch2(g.file("/model/bl/bl190101.wismt")));
    CHECK(g.file("/model/bl/bl190101.wimdo") == none);
    CHECK(g.file("/model/bl/bl210101.wismt") == damaged);
    CHECK(g.file("/model/bl/bl150101.wismt") == g.mod_wismt);
    CHECK(g.file("/model/bl/bl150101.wimdo") == other);
}

NXTEST(shader_names_are_read_in_any_order_of_the_programs) {
    const Bytes stock = wismt(true, spch({"gMatCol", "gMatSkin", "gMatHair"}), pattern(16, 1));
    auto result = [&](const Bytes& shaders) {
        nxrt::monolith::WismtTransplantResult out;
        const Bytes mod = wismt(false, shaders, pattern(16, 2));
        return transplant_wismt_shaders(mod.data(), mod.size(), stock.data(), stock.size(), out) ? static_cast<int>(out.iface.stock_only) : -1;
    };
    CHECK_EQ(result(spch({"gMatCol", "gMatSkin", "gMatHair"})), 0);
    CHECK_EQ(result(spch({"gMatCol", "gMatSkin", "gMatHair"}, {2, 1, 0})), 0);
    CHECK_EQ(result(spch({"gMatCol", "gMatSkin", "gMatOther"})), -1);
    CHECK_EQ(result(spch({"gMatCol", "gMatSkin", "gMatOther"}, {2, 1, 0})), -1);       // the same shaders, stored the other way round
}
