// SPDX-License-Identifier: GPL-3.0-or-later
// Monolith Soft's archives for the runtime's mod loader: see archives.h for what a mod may hold.
// The game's main archive is a pair: bf2.arh / bf2.ard (Xenoblade Chronicles 2) or bf3.arh / bf3.ard (3), an 'arh1' index and its data.
// Nothing is repacked: the archive only looks longer than it is, and the bytes past its end come from the mods.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "nxrt/monolith/archives.h"

#include "wismt_patch.h"

#ifdef _WIN32
#include <windows.h>
#else
#include "nxrt/win_compat.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <system_error>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/romfs.h"

namespace nxrt::monolith {
namespace {

using romfs::find_kid;
using romfs::long_path;
using romfs::lower_ascii;
using romfs::ModFile;
using romfs::Node;
using romfs::read_whole_host_file;
using romfs::to_utf8;

std::vector<std::pair<std::string, std::string>> g_costume_mods;    // see archives.h
std::vector<std::array<std::string, 3>> g_wardrobe_mods;

void put32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

bool is_main_arh(const std::string& n) { return n == "bf2.arh" || n == "bf3.arh"; }
bool is_main_ard(const std::string& n) { return n == "bf2.ard" || n == "bf3.ard"; }

// A .wimdo under model/ marks a costume a mod replaces: its rig, mesh and shader set go by the path a model request uses.
void record_costume_mod(const std::string& key, const std::string& mod) {
    constexpr std::string_view kPrefix = "model/", kWimdo = ".wimdo";
    if (key.size() <= kPrefix.size() + kWimdo.size() || !key.starts_with(kPrefix) || !key.ends_with(kWimdo)) return;
    g_costume_mods.emplace_back(key.substr(kPrefix.size(), key.size() - kPrefix.size() - kWimdo.size()), mod);
}

struct TailSlice {
    enum class Kind : uint8_t { RawFile = 0, StoredXbc1 = 1, PrefixAndFile = 2 };
    Kind kind = Kind::RawFile;
    std::wstring path;              // <mod>/.ard/append.bin OR loose mod file
    uint64_t offset = 0;            // relative byte offset within the virtual concatenated tail [0, tail_size)
    uint64_t size = 0;              // virtual byte size served by this slice
    uint64_t raw_size = 0;          // StoredXbc1: uncompressed loose file size
    uint32_t adler32 = 1;           // StoredXbc1: zlib Adler-32 trailer
    std::array<uint8_t, 0x30> xbc1_hdr{};   // StoredXbc1: 48-byte xbc1 header
    std::vector<uint8_t> prefix;    // PrefixAndFile: patched DRSM header + stream[0]
    uint64_t file_skip = 0;         // PrefixAndFile: offset in `path` where stream[1+] begins
    std::string owner;
};

struct ArhLayer {
    std::wstring path;    // <mod>/romfs/bf2.arh
    uint64_t tail_base = 0;
    bool has_tail = false;
    std::string owner;
};

// A splice replaces bytes of an archive in the game's romfs at a fixed offset: <mod>/.ard/<archive>/<hex offset>.bin
// overwrites /<archive>.ard from that offset on. It is how a mod changes one record of an archive whose index has no
// offsets to repoint (Xenoblade X's arh2): the new record is packed to fit the old record's slot. Read into memory at
// build, so splices are meant to be small; the last writer wins where two overlap.
struct Splice {
    std::string archive_path;   // "/sts.ard"
    uint64_t off = 0;
    std::vector<uint8_t> data;
    std::string owner;
};
constexpr uint64_t kMaxSpliceBytes = 64ull << 20;

// A ready-made archive record: the file and its size.
struct ArdRec {
    std::wstring path;
    uint64_t size = 0;
};

// What the enabled mods hold besides plain files.
struct ModsResult {
    std::map<std::string, std::wstring> recs;       // lower-case normalized path (forward slashes) -> <mod>/.ard/<name>.rec
    std::vector<TailSlice> tails;                   // lowest -> highest priority, concatenated after the archive's end
    std::vector<ArhLayer> arh_layers;               // lowest -> highest priority bf2.arh overrides
    std::vector<Splice> splices;                    // lowest -> highest priority
    uint64_t tail_size = 0;
};

// Decodes the Monolith Soft 'arh1' radix trie + string buffer (matching tools/mods/arh_index.py) so we can map
// full logical archive paths (e.g. "bdat/common.bdat") to their 24-byte entry indices and offsets.
struct ArhEntryInfo {
    uint32_t idx = 0;
    uint64_t offset = 0;
    uint32_t comp = 0;
    uint32_t unc = 0;
    uint32_t flags = 0;
};

std::map<std::string, ArhEntryInfo> decode_arh_path_map(const std::vector<uint8_t>& arh) {
    std::map<std::string, ArhEntryInfo> out;
    if (arh.size() < 0x28 || std::memcmp(arh.data(), "arh1", 4) != 0) return out;
    auto get32 = [&](size_t off) -> uint32_t {
        return uint32_t(arh[off]) | (uint32_t(arh[off + 1]) << 8) |
               (uint32_t(arh[off + 2]) << 16) | (uint32_t(arh[off + 3]) << 24);
    };
    auto get64 = [&](size_t off) -> uint64_t {
        return uint64_t(get32(off)) | (uint64_t(get32(off + 4)) << 32);
    };
    const uint32_t str_off = get32(0x0C), str_sz = get32(0x10);
    const uint32_t trie_off = get32(0x14), trie_sz = get32(0x18);
    const uint32_t ent_off = get32(0x1C), ent_cnt = get32(0x20);
    const uint32_t key = get32(0x24);
    if (str_off < 0x28 || str_sz < 4 || trie_off < 0x28 || trie_sz < 8 ||
        static_cast<uint64_t>(str_off) + str_sz > arh.size() ||
        static_cast<uint64_t>(trie_off) + trie_sz > arh.size() ||
        static_cast<uint64_t>(ent_off) + static_cast<uint64_t>(ent_cnt) * 24 > arh.size()) {
        return out;
    }
    auto xor4 = [](const uint8_t* src, size_t len, uint32_t k) {
        std::vector<uint8_t> d(src, src + len);
        const uint8_t pad[4] = {
            static_cast<uint8_t>(k & 0xFFu), static_cast<uint8_t>((k >> 8) & 0xFFu),
            static_cast<uint8_t>((k >> 16) & 0xFFu), static_cast<uint8_t>((k >> 24) & 0xFFu)
        };
        for (size_t i = 0; i < len; ++i) d[i] ^= pad[i & 3u];
        return d;
    };
    constexpr uint32_t kTrieXor = 0x0C0CACACu;
    const std::vector<uint8_t> dec_str = xor4(arh.data() + str_off, str_sz, key ^ kTrieXor ^ 0xFFFFFFFFu);
    const std::vector<uint8_t> dec_trie = xor4(arh.data() + trie_off, trie_sz, key ^ kTrieXor);
    const size_t n_nodes = dec_trie.size() / 8;
    auto trie_i32 = [&](size_t node, int field) -> int32_t {
        const size_t p = node * 8 + static_cast<size_t>(field) * 4;
        const uint32_t u = uint32_t(dec_trie[p]) | (uint32_t(dec_trie[p + 1]) << 8) |
                           (uint32_t(dec_trie[p + 2]) << 16) | (uint32_t(dec_trie[p + 3]) << 24);
        return static_cast<int32_t>(u);
    };
    for (size_t node = 1; node < n_nodes; ++node) {
        const int32_t a = trie_i32(node, 0), b = trie_i32(node, 1);
        if (b >= 0) continue;
        const int64_t par = -static_cast<int64_t>(b) - 1;
        if (par < 0 || static_cast<size_t>(par) >= n_nodes) continue;
        const int32_t pa = trie_i32(static_cast<size_t>(par), 0);
        if (pa >= 0) continue;
        const int64_t edge = (-static_cast<int64_t>(pa) - 1) ^ static_cast<int64_t>(node);
        if (edge < 0 || edge >= 256) continue;
        std::string tail;
        uint32_t idx = 0;
        if (a > 0) {
            size_t pos = static_cast<size_t>(a) + 1;
            size_t nul = pos;
            while (nul < dec_str.size() && dec_str[nul] != 0) ++nul;
            if (nul + 5 > dec_str.size()) continue;
            tail.assign(reinterpret_cast<const char*>(dec_str.data() + pos), nul - pos);
            idx = uint32_t(dec_str[nul + 1]) | (uint32_t(dec_str[nul + 2]) << 8) |
                  (uint32_t(dec_str[nul + 3]) << 16) | (uint32_t(dec_str[nul + 4]) << 24);
        } else if (edge == 0 && a < 0) {
            idx = static_cast<uint32_t>(-static_cast<int64_t>(a) - 1);
        } else {
            continue;
        }
        if (idx >= ent_cnt) continue;
        size_t cur = node;
        std::string prefix;
        bool ok = true;
        for (int steps = 0; cur > 0; ++steps) {
            if (steps > 1024) { ok = false; break; }
            const int32_t cb = trie_i32(cur, 1);
            if (cb >= 0) { ok = false; break; }
            const int64_t p = -static_cast<int64_t>(cb) - 1;
            if (p < 0 || static_cast<size_t>(p) >= n_nodes) { ok = false; break; }
            const int32_t pa2 = trie_i32(static_cast<size_t>(p), 0);
            if (pa2 >= 0) { ok = false; break; }
            const int64_t ch = (-static_cast<int64_t>(pa2) - 1) ^ static_cast<int64_t>(cur);
            if (ch < 0 || ch >= 256) { ok = false; break; }
            if (ch != 0) prefix.push_back(static_cast<char>(ch));
            cur = static_cast<size_t>(p);
        }
        if (!ok) continue;
        std::reverse(prefix.begin(), prefix.end());
        std::string full = lower_ascii(prefix + tail);
        while (!full.empty() && full[0] == '/') full.erase(full.begin());
        const size_t epos = static_cast<size_t>(ent_off) + static_cast<size_t>(idx) * 24;
        out[full] = ArhEntryInfo{idx, get64(epos), get32(epos + 8), get32(epos + 12), get32(epos + 16)};
    }
    return out;
}

bool compute_file_adler32(const std::wstring& path, uint32_t* out_adler, uint8_t first4[4]) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    uint32_t s1 = 1, s2 = 0;
    uint8_t buf[65536];
    DWORD got = 0;
    bool first = true;
    std::memset(first4, 0, 4);
    while (ReadFile(h, buf, sizeof buf, &got, nullptr) && got > 0) {
        if (first) {
            std::memcpy(first4, buf, std::min<DWORD>(got, 4));
            first = false;
        }
        for (DWORD i = 0; i < got; ++i) {
            s1 += buf[i];
            if (s1 >= 65521u) s1 -= 65521u;
            s2 += s1;
            if (s2 >= 65521u) s2 -= 65521u;
        }
    }
    CloseHandle(h);
    *out_adler = (s2 << 16) | s1;
    return true;
}

bool read_host_range(const std::wstring& path, uint64_t offset, uint64_t len, std::vector<uint8_t>& out) {
    out.clear();
    if (len == 0 || len > 128ull * 1024ull * 1024ull) return false;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(len));
    size_t done = 0;
    while (done < out.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(out.size() - done, 1u << 24));
        DWORD got = 0;
        if (!ReadFile(h, out.data() + done, chunk, &got, nullptr) || got == 0) {
            CloseHandle(h);
            out.clear();
            return false;
        }
        done += got;
    }
    CloseHandle(h);
    return true;
}

// [mods] wismt_donor = "<served path>=<donor path>" (comma-separated pairs, case-insensitive): graft a mod's
// NS1 .wismt against the shader table of a DIFFERENT stock identity than its own basename. A wardrobe-slot mod
// is usually a costume of one identity re-keyed under the identity whose slot it borrows; its materials, textures
// and shader names belong to the source identity, and the same-basename heuristic would graft the wrong programs.
const std::map<std::string, std::string>& wismt_donors() {
    static const std::map<std::string, std::string> m = [] {
        std::map<std::string, std::string> out;
        std::string s = config_get_str("mods", "wismt_donor", "");
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        size_t i = 0;
        while (i < s.size()) {
            size_t j = s.find(',', i);
            if (j == std::string::npos) j = s.size();
            const std::string pair = s.substr(i, j - i);
            const size_t eq = pair.find('=');
            auto trim = [](std::string t) {
                while (!t.empty() && (t.front() == ' ' || t.front() == '/')) t.erase(t.begin());
                while (!t.empty() && t.back() == ' ') t.pop_back();
                return t;
            };
            if (eq != std::string::npos) {
                const std::string k = trim(pair.substr(0, eq)), v = trim(pair.substr(eq + 1));
                if (!k.empty() && !v.empty()) out[k] = v;
            }
            i = j + 1;
        }
        return out;
    }();
    return m;
}

// Detects a Switch 1 (.wismt with flags & 0x30 == 0) loose mod overriding a Switch 2 (3.0.1) stock archive entry
// and transplants the stock SPCH shader chunk on the fly so native 3.0.1 motion vectors and shader cache are used.
bool try_upgrade_ns1_wismt(const std::wstring& mod_path, uint64_t mod_size,
                           const std::wstring& vanilla_ard, const ArhEntryInfo& stock_ent,
                           WismtTransplantResult& out, std::string* reason = nullptr,
                           bool strict = true) {
    auto fail = [&](std::string msg) {
        if (reason) *reason = std::move(msg);
        return false;
    };
    if (mod_size < 0x40 || stock_ent.comp < 0x40) return fail("too small");

    std::vector<uint8_t> mod_hdr_buf;
    if (!read_host_range(mod_path, 0, std::min<uint64_t>(mod_size, 65536ull), mod_hdr_buf)) {
        return fail("mod header read failed");
    }
    DrsmHeaderInfo mod_hdr{};
    if (!parse_drsm_header(mod_hdr_buf.data(), mod_hdr_buf.size(), mod_hdr)) {
        return fail("unrecognized DRSM header");
    }
    if (!is_ns1_drsm_flags(mod_hdr.flags)) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "already ns2 flags=0x%x", mod_hdr.flags);
        return fail(buf);  // already Switch 2: no-op
    }
    if (mod_hdr.prefix_bytes() > mod_size) return fail("mod prefix exceeds file size");

    std::vector<uint8_t> stock_hdr_buf;
    if (!read_host_range(vanilla_ard, stock_ent.offset, std::min<uint64_t>(stock_ent.comp, 65536ull), stock_hdr_buf)) {
        return fail("stock header read failed");
    }
    DrsmHeaderInfo stock_hdr{};
    if (!parse_drsm_header(stock_hdr_buf.data(), stock_hdr_buf.size(), stock_hdr)) {
        return fail("unrecognized stock DRSM header");
    }
    if (is_ns1_drsm_flags(stock_hdr.flags)) {
        char buf[36];
        std::snprintf(buf, sizeof buf, "stock donor not ns2 flags=0x%x", stock_hdr.flags);
        return fail(buf);
    }
    if (stock_hdr.prefix_bytes() > stock_ent.comp) return fail("stock prefix exceeds entry size");

    std::vector<uint8_t> mod_prefix, stock_prefix;
    if (!read_host_range(mod_path, 0, mod_hdr.prefix_bytes(), mod_prefix)) return fail("mod prefix read failed");
    if (!read_host_range(vanilla_ard, stock_ent.offset, stock_hdr.prefix_bytes(), stock_prefix)) {
        return fail("stock prefix read failed");
    }

    return transplant_wismt_shaders(mod_prefix.data(), mod_prefix.size(),
                                         stock_prefix.data(), stock_prefix.size(), out, reason, strict);
}

// A wardrobe-slot mod lays a same-basename model in its own romfs folder (model/<slot>/<name>.wismt), a NEW path
// rather than a stock override, so it skips the archive-override transplant above and the game faults parsing the
// raw Switch 1 stream. Transplant each such added .wismt against the same-basename Switch 2 archive entry and
bool write_cached_file(const std::filesystem::path& out_path, const uint8_t* a, size_t a_len,
                       const uint8_t* b = nullptr, size_t b_len = 0) {
    std::ofstream of(out_path, std::ios::binary | std::ios::trunc);
    if (!of.good()) return false;
    if (a && a_len) of.write(reinterpret_cast<const char*>(a), static_cast<std::streamsize>(a_len));
    if (b && b_len) of.write(reinterpret_cast<const char*>(b), static_cast<std::streamsize>(b_len));
    return of.good();
}

bool sync_wimdo_to_cache(const std::wstring& wimdo_host, const WismtTransplantResult& tr, uint64_t hash,
                         const std::filesystem::path& cache, std::wstring& out_host, uint64_t& out_size) {
    std::vector<uint8_t> wbuf;
    if (!read_whole_host_file(wimdo_host, wbuf)) return false;
    if (wbuf.size() >= 0x28 && std::memcmp(wbuf.data(), "DMXM", 4) == 0 && std::all_of(wbuf.begin() + 0x24, wbuf.begin() + 0x28, [](uint8_t b) { return b == 0; })) {
        out_host = wimdo_host;          // it holds no copy of the stream header: nothing to update
        out_size = wbuf.size();
        return true;
    }
    if (!patch_wimdo_stream_header(wbuf, tr.prefix.data(), tr.prefix.size())) return false;
    char wnm[80];
    std::snprintf(wnm, sizeof wnm, "%016llx.wimdo", static_cast<unsigned long long>(hash));
    const std::filesystem::path wout = cache / wnm;
    if (!write_cached_file(wout, wbuf.data(), wbuf.size())) return false;
    out_host = long_path(wout.wstring());
    out_size = wbuf.size();
    return true;
}

// serve the upgraded bytes from a cache file. Never fails the build: on any problem the mod keeps its own file.
void upgrade_slot_wismt_node(Node& f, const std::map<std::string, ArhEntryInfo>& arh_map,
                             const std::wstring& vanilla_ard, const std::filesystem::path& cache, bool strict,
                             Node* parent = nullptr) {
    if (f.is_dir) {
        for (Node& k : f.kids) upgrade_slot_wismt_node(k, arh_map, vanilla_ard, cache, strict, &f);
        return;
    }
    if (f.size < 0x40) return;
    std::string p = f.path;
    for (char& c : p) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (p.size() < 6 || p.compare(p.size() - 6, 6, ".wismt") != 0) return;
    std::string rel = p;
    while (!rel.empty() && rel[0] == '/') rel.erase(rel.begin());
    if (arh_map.count(rel)) return;   // a stock override: handled by the archive-override path
    const size_t slash = p.rfind('/');
    const std::string base = (slash == std::string::npos) ? p : p.substr(slash + 1);
    if (base.empty()) return;
    // Quick header check: leave already-Switch-2 (or non-DRSM) .wismt files untouched without donor lookup/warning spam.
    {
        std::vector<uint8_t> hdr;
        if (!read_host_range(f.host, 0, std::min<uint64_t>(f.size, 0x40ull), hdr) || hdr.size() < 0x18) return;
        if (std::memcmp(hdr.data(), "DRSM", 4) != 0) return;
        const uint32_t main_off = uint32_t(hdr[0x0C]) | (uint32_t(hdr[0x0D]) << 8) |
                                  (uint32_t(hdr[0x0E]) << 16) | (uint32_t(hdr[0x0F]) << 24);
        if (static_cast<uint64_t>(main_off) + 8 <= hdr.size()) {
            const uint32_t flags = uint32_t(hdr[main_off + 4]) | (uint32_t(hdr[main_off + 5]) << 8) |
                                   (uint32_t(hdr[main_off + 6]) << 16) | (uint32_t(hdr[main_off + 7]) << 24);
            if (!is_ns1_drsm_flags(flags)) return;
        }
    }
    const ArhEntryInfo* donor = nullptr;
    std::string donor_path;
    // [mods] wismt_donor override first: a costume re-keyed under a borrowed identity must graft its own
    // source identity's shader table, not the borrowed one's.
    const auto& dn = wismt_donors();
    if (auto it = dn.find(rel); it != dn.end()) {
        if (auto dh = arh_map.find(it->second); dh != arh_map.end() && dh->second.flags == 0) {
            donor = &dh->second;
            donor_path = dh->first;
        } else {
            NXLOG_W("mods", "mods: slot wismt %s: wismt_donor target %s not in bf2.arh; falling back to basename",
                    p.c_str(), it->second.c_str());
        }
    }
    if (!donor) {
        for (const auto& kv : arh_map) {
            const size_t s2 = kv.first.rfind('/');
            const std::string b2 = (s2 == std::string::npos) ? kv.first : kv.first.substr(s2 + 1);
            if (b2 == base && kv.second.flags == 0) { donor = &kv.second; donor_path = kv.first; break; }
        }
    }
    // Novel wardrobe-slot identity (e.g. bl160201.wismt, pc150101.wismt) has no same-basename entry in bf2.arh:
    // fall back to the character's base identity (bl000201.wismt / pc000101.wismt), which Switch 1 mods target.
    if (!donor && base.size() == 14 && (base.compare(0, 2, "bl") == 0 || base.compare(0, 2, "pc") == 0)) {
        const std::string base_id = base.substr(0, 2) + "00" + base.substr(4);
        for (const auto& kv : arh_map) {
            const size_t s2 = kv.first.rfind('/');
            const std::string b2 = (s2 == std::string::npos) ? kv.first : kv.first.substr(s2 + 1);
            if (b2 == base_id && kv.second.flags == 0) {
                donor = &kv.second;
                donor_path = kv.first;
                NXLOG_I("mods", "mods: slot wismt %s: using base-identity donor %s", p.c_str(), kv.first.c_str());
                break;
            }
        }
    }
    if (!donor) return;
    WismtTransplantResult tr;
    std::string reason;
    if (!try_upgrade_ns1_wismt(f.host, f.size, vanilla_ard, *donor, tr, &reason, strict)) {
        NXLOG_W("mods", "mods: slot wismt %s not upgraded (%s)", p.c_str(), reason.c_str());
        return;
    }
    const uint64_t tail = f.size - tr.mod_file_skip;
    std::vector<uint8_t> modtail;
    if (tail && !read_host_range(f.host, tr.mod_file_skip, tail, modtail)) return;
    uint64_t h = 1469598103934665603ull;
    for (wchar_t wc : f.host) { h ^= static_cast<uint64_t>(static_cast<uint16_t>(wc)); h *= 1099511628211ull; }
    for (unsigned char c : donor_path) { h ^= c; h *= 1099511628211ull; }
    h ^= f.size ^ (strict ? 1ull : 0ull);
    h *= 1099511628211ull;
    char nm[80];
    std::snprintf(nm, sizeof nm, "%016llx.wismt", static_cast<unsigned long long>(h));
    const std::filesystem::path out_path = cache / nm;
    if (!write_cached_file(out_path, tr.prefix.data(), tr.prefix.size(), tail ? modtail.data() : nullptr, tail)) return;
    // The two files go together: an upgraded .wismt beside a .wimdo that still describes the old one breaks the model.
    if (parent && base.size() > 6) {
        const std::string want_wimdo = base.substr(0, base.size() - 6) + ".wimdo";
        for (Node& sib : parent->kids) {
            if (sib.is_dir || lower_ascii(sib.name) != want_wimdo) continue;
            if (!sync_wimdo_to_cache(sib.host, tr, h, cache, sib.host, sib.size)) {
                NXLOG_W("mods", "mods: slot wismt %s not upgraded (its .wimdo could not be updated)", p.c_str());
                return;
            }
            sib.src = 0;
            break;
        }
    }
    f.host = long_path(out_path.wstring());
    f.src = 0;
    f.size = tr.prefix.size() + tail;
    NXLOG_I("mods", "mods: slot wismt %s upgraded to NS2 (%u shaders)", p.c_str(), tr.shader_count);
}

// Normalizes a 1RAS (SAR1) model .arc buffer in-place for `stem` (e.g. "bl500201"): renames .skl/.skd TOC
// entries to match `stem` and sets SAR1 version to 257 (0x0101, linear strcmp lookup in f_71007193c0).
bool normalize_arc_bytes(std::vector<uint8_t>& buf, const std::string& stem) {
    if (buf.size() < 0x20 || std::memcmp(buf.data(), "1RAS", 4) != 0) return false;
    auto rd32 = [&](size_t off) -> uint32_t {
        return uint32_t(buf[off]) | (uint32_t(buf[off + 1]) << 8) |
               (uint32_t(buf[off + 2]) << 16) | (uint32_t(buf[off + 3]) << 24);
    };
    const uint32_t version = rd32(0x08);
    const uint32_t count = rd32(0x0C);
    const uint32_t toc_off = rd32(0x10);
    if (count == 0 || count > 64 || toc_off < 0x20u ||
        static_cast<uint64_t>(toc_off) + static_cast<uint64_t>(count) * 64ull > buf.size())
        return false;

    bool changed = false;
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t* ent = buf.data() + toc_off + static_cast<size_t>(i) * 64;
        char ename[53] = {};
        std::memcpy(ename, ent + 0x0C, 52);
        std::string s(ename);
        const size_t dot = s.find('.');
        if (dot != std::string::npos) {
            std::string ext = lower_ascii(s.substr(dot));
            if (ext == ".skl" || ext == ".skd") {
                const std::string want = stem + ext;
                if (want.size() < 52 && s != want) {
                    std::memset(ent + 0x0C, 0, 52);
                    std::memcpy(ent + 0x0C, want.data(), want.size());
                    changed = true;
                }
            }
        }
    }
    if (version >= 258u) {
        put32(buf.data() + 0x08, 257u);
        changed = true;
    }
    return changed;
}

// A wardrobe-slot mod ships a novel-identity .arc (e.g. model/bl/bl150201.arc) copied/re-keyed from another
// costume. Normalize any added model/*.arc so both .skd and .skl resolve natively at boot. Never fails the build.
void repair_slot_arc_node(Node& f, const std::map<std::string, ArhEntryInfo>& arh_map,
                          const std::filesystem::path& cache) {
    if (f.is_dir) {
        for (Node& k : f.kids) repair_slot_arc_node(k, arh_map, cache);
        return;
    }
    if (f.size < 0x20 || f.size > (16ull << 20)) return;
    std::string p = lower_ascii(f.path);
    if (p.size() < 5 || p.compare(p.size() - 4, 4, ".arc") != 0) return;
    if (p.find("/model/") == std::string::npos) return;
    std::string rel = p;
    while (!rel.empty() && rel[0] == '/') rel.erase(rel.begin());
    if (arh_map.count(rel)) return;   // stock override: leave untouched
    const size_t slash = p.rfind('/');
    const std::string base = (slash == std::string::npos) ? p : p.substr(slash + 1);
    if (base.size() <= 4) return;
    const std::string stem = base.substr(0, base.size() - 4);

    std::vector<uint8_t> buf;
    if (!read_whole_host_file(f.host, buf)) return;
    if (!normalize_arc_bytes(buf, stem)) return;

    uint64_t h = 1469598103934665603ull;
    for (wchar_t wc : f.host) { h ^= static_cast<uint64_t>(static_cast<uint16_t>(wc)); h *= 1099511628211ull; }
    for (unsigned char c : stem) { h ^= c; h *= 1099511628211ull; }
    h ^= buf.size();
    h *= 1099511628211ull;
    char nm[80];
    std::snprintf(nm, sizeof nm, "%016llx.arc", static_cast<unsigned long long>(h));
    const std::filesystem::path out_path = cache / nm;
    if (!write_cached_file(out_path, buf.data(), buf.size())) return;
    f.host = long_path(out_path.wstring());
    f.src = 0;
    f.size = buf.size();
    NXLOG_I("mods", "mods: slot arc %s normalized for identity '%s' (SAR1 v257)", p.c_str(), stem.c_str());
}

// Sibling "wardrobe" folder next to [fs] mods: drop any unmodified skin-replacement mod folder here and it is
// auto-mounted into a fresh non-colliding slot (bl15xxxx..bl39xxxx / pc15xxxx..pc39xxxx) without touching stock.
std::filesystem::path wardrobe_root_dir() {
    const std::string mods_s = config_get_str("fs", "mods", "mods");
    std::filesystem::path p = mods_s.empty() ? std::filesystem::path("wardrobe")
                                             : (std::filesystem::path(mods_s).parent_path() / "wardrobe");
    if (p.empty()) p = "wardrobe";
    return p;
}

bool has_wardrobe_mods() {
    std::error_code ec;
    const std::filesystem::path dir = wardrobe_root_dir();
    if (!std::filesystem::is_directory(dir, ec)) return false;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::string name;
        if (!to_utf8(it->path().filename().wstring(), name) || name.empty() || name[0] == '.') continue;
        if (std::filesystem::is_directory(it->symlink_status(ec))) return true;
    }
    return false;
}

bool extract_ard_file(const std::wstring& vanilla_ard, const ArhEntryInfo& ent, std::vector<uint8_t>& out) {
    out.clear();
    if (ent.comp == 0 || ent.comp > (32ull << 20)) return false;
    if (ent.flags == 0) return read_host_range(vanilla_ard, ent.offset, ent.comp, out);
    // Compressed bf2.ard entries start with a 0x30-byte xbc1 header followed by `cmp` bytes of zlib payload
    // (ent.comp in bf2.arh is `cmp` without the 0x30 header). Read the header first so either convention works.
    std::vector<uint8_t> hdr;
    if (!read_host_range(vanilla_ard, ent.offset, 0x30ull, hdr) || hdr.size() < 0x30) return false;
    if (std::memcmp(hdr.data(), "xbc1", 4) != 0) return false;
    auto rd32 = [&](size_t off) -> uint32_t {
        return uint32_t(hdr[off]) | (uint32_t(hdr[off + 1]) << 8) |
               (uint32_t(hdr[off + 2]) << 16) | (uint32_t(hdr[off + 3]) << 24);
    };
    const uint32_t unc = rd32(0x08);
    const uint32_t cmp = rd32(0x0C);
    if (unc == 0 || unc > (32u << 20) || cmp == 0 || cmp > (32u << 20)) return false;
    std::vector<uint8_t> payload;
    if (!read_host_range(vanilla_ard, ent.offset + 0x30ull, cmp, payload) || payload.size() < cmp) return false;
    return inflate_zlib(payload.data(), cmp, unc, out);
}

void insert_virtual_file(Node& root, const std::string& rel_path, const std::wstring& host, uint64_t size) {
    Node* d = &root;
    size_t at = 0;
    for (size_t slash; (slash = rel_path.find('/', at)) != std::string::npos; at = slash + 1) {
        const std::string seg = rel_path.substr(at, slash - at);
        Node* hit = find_kid(*d, seg);
        if (!hit) {
            Node k;
            k.name = seg;
            k.path = d->path + "/" + seg;
            k.is_dir = true;
            d->kids.push_back(std::move(k));
            std::sort(d->kids.begin(), d->kids.end(), [](const Node& a, const Node& b) { return a.name < b.name; });
            hit = find_kid(*d, seg);
        }
        if (!hit || !hit->is_dir) return;
        d = hit;
    }
    const std::string fname = rel_path.substr(at);
    if (fname.empty()) return;
    Node* hit = find_kid(*d, fname);
    if (hit && !hit->is_dir) {
        hit->host = host;
        hit->src = 0;
        hit->size = size;
        return;
    }
    Node k;
    k.name = fname;
    k.path = d->path + "/" + fname;
    k.host = host;
    k.size = size;
    d->kids.push_back(std::move(k));
    std::sort(d->kids.begin(), d->kids.end(), [](const Node& a, const Node& b) { return a.name < b.name; });
}

// Recursively finds valid 8-char bl/pc .wimdo files inside a drop-in wardrobe mod folder (tolerates any nesting).
std::vector<std::filesystem::path> find_wardrobe_wimdos(const std::filesystem::path& mod_dir) {
    std::vector<std::filesystem::path> out;
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(mod_dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        std::string fn;
        if (!to_utf8(it->path().filename().wstring(), fn)) continue;
        const std::string low = lower_ascii(fn);
        if (low.size() != 14 || low.compare(8, 6, ".wimdo") != 0) continue;
        const std::string prefix = low.substr(0, 2);
        if (prefix != "bl" && prefix != "pc") continue;
        bool digits_ok = true;
        for (size_t k = 2; k < 8; ++k) {
            if (low[k] < '0' || low[k] > '9') { digits_ok = false; break; }
        }
        if (digits_ok) out.push_back(it->path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

// Allocates a non-colliding costume slot: digits 15..99 for standard story characters (source group 00..14),
// or digits 60..99 for Rare/Torna/DLC Blades (source group 20..99), skipping stock family prefixes (20, 30, 40,
// 50, 70) and checking both used_slots and bf2.arh so slots never collide with stock or each other.
bool allocate_wardrobe_slot(const std::string& model_dir, int source_group, const std::string& char_code,
                            const std::map<std::string, ArhEntryInfo>& arh_map,
                            std::map<std::string, int>& next_slot,
                            std::set<std::string>& used_slots,
                            std::string& slot_stem, std::string& slot_id) {
    const bool is_standard = (source_group < 20);
    const int range_start = is_standard ? 15 : 60;
    const int range_end = 99;
    const std::string bucket_key = model_dir + (is_standard ? "/std/" : "/ext/") + char_code;
    int& num = next_slot[bucket_key];
    if (num == 0) num = range_start;
    while (num <= range_end) {
        const int cand = num++;
        if (cand == 20 || cand == 30 || cand == 40 || cand == 50 || cand == 70) continue;
        char num_str[4];
        std::snprintf(num_str, sizeof num_str, "%02d", cand);
        slot_stem = model_dir + num_str + char_code;
        slot_id = model_dir + "/" + slot_stem;
        if (used_slots.count(slot_id)) continue;
        if (!arh_map.count("model/" + slot_id + ".wimdo") && !arh_map.count("model/" + slot_id + ".arc")) {
            used_slots.insert(slot_id);
            return true;
        }
    }
    slot_stem.clear();
    slot_id.clear();
    return false;
}

// Builds an ordered list of stock 3.0.1 .wismt donors for a character: source stem first, then (for standard
// story costumes 00..14) the 00 base costume and other 00..14 costumes of the same character.
std::vector<std::pair<std::string, const ArhEntryInfo*>> build_character_wismt_donors(
    const std::string& model_dir, int source_group, const std::string& source_stem, const std::string& base_stem,
    const std::map<std::string, ArhEntryInfo>& arh_map) {
    std::vector<std::pair<std::string, const ArhEntryInfo*>> donors;
    auto add_donor = [&](const std::string& donor_key) {
        for (const auto& existing : donors) {
            if (existing.first == donor_key) return;
        }
        if (auto it = arh_map.find(donor_key); it != arh_map.end() && it->second.flags == 0) {
            donors.emplace_back(donor_key, &it->second);
        }
    };
    add_donor("model/" + model_dir + "/" + source_stem + ".wismt");
    if (source_group < 20) {
        add_donor("model/" + model_dir + "/" + base_stem + ".wismt");
        const std::string char_prefix = "model/" + model_dir + "/" + model_dir;
        const std::string char_suffix = source_stem.substr(4) + ".wismt";
        for (const auto& kv : arh_map) {
            if (kv.second.flags != 0) continue;
            if (kv.first.size() != char_prefix.size() + 2 + char_suffix.size()) continue;
            if (kv.first.compare(0, char_prefix.size(), char_prefix) != 0) continue;
            if (kv.first.compare(kv.first.size() - char_suffix.size(), char_suffix.size(), char_suffix) != 0) continue;
            const char d0 = kv.first[char_prefix.size()];
            const char d1 = kv.first[char_prefix.size() + 1];
            if (d0 >= '0' && d0 <= '9' && d1 >= '0' && d1 <= '9' && ((d0 - '0') * 10 + (d1 - '0')) < 20) {
                add_donor(kv.first);
            }
        }
    }
    return donors;
}

void apply_wardrobe_mods(Node& root, const std::filesystem::path& host_abs,
                         const std::map<std::string, ArhEntryInfo>& arh_map, const std::wstring& vanilla_ard,
                         const std::filesystem::path& cache, bool strict) {
    {
        std::error_code e;
        const std::filesystem::path want = std::filesystem::absolute(
            std::filesystem::path(config_get_str("fs", "romfs", "game/romfs")), e);
        if (e || !std::filesystem::exists(want, e)) return;
        if (!std::filesystem::equivalent(want, host_abs, e) || e) return;
    }
    std::error_code ec;
    const std::filesystem::path wdir = wardrobe_root_dir();
    if (!std::filesystem::is_directory(wdir, ec)) return;

    std::vector<std::string> folders;
    for (std::filesystem::directory_iterator it(wdir, ec), end; !ec && it != end; it.increment(ec)) {
        std::string name;
        if (!to_utf8(it->path().filename().wstring(), name) || name.empty() || name[0] == '.') continue;
        if (std::filesystem::is_directory(it->symlink_status(ec))) folders.push_back(std::move(name));
    }
    if (folders.empty()) return;
    std::sort(folders.begin(), folders.end());

    std::map<std::string, int> next_slot;
    std::set<std::string> used_slots;
    // Slots other mods fill with plain files are taken too.
    for (const Node& model : root.kids) {
        if (!model.is_dir || lower_ascii(model.name) != "model") continue;
        for (const Node& dir : model.kids) {
            const std::string dir_name = lower_ascii(dir.name);
            if (!dir.is_dir || (dir_name != "bl" && dir_name != "pc")) continue;
            for (const Node& file : dir.kids)
                if (!file.is_dir) used_slots.insert(dir_name + "/" + lower_ascii(file.name.substr(0, file.name.find('.'))));
        }
    }
    unsigned mounted = 0;
    for (const std::string& folder : folders) {
        const auto wimdos = find_wardrobe_wimdos(wdir / folder);
        if (wimdos.empty()) {
            NXLOG_W("mods", "mods: wardrobe/%s contains no character .wimdo (bl/pc): skipped", folder.c_str());
            continue;
        }
        for (const std::filesystem::path& wimdo_path : wimdos) {
            std::string filename;
            if (!to_utf8(wimdo_path.filename().wstring(), filename)) continue;
            const std::string source_stem = lower_ascii(filename).substr(0, 8);
            const std::string model_dir = source_stem.substr(0, 2);
            const int source_group = (source_stem[2] - '0') * 10 + (source_stem[3] - '0');
            const std::string char_code = source_stem.substr(4);
            const std::string source_model = model_dir + "/" + source_stem;

            std::string slot_stem, slot_id;
            if (!allocate_wardrobe_slot(model_dir, source_group, char_code, arh_map, next_slot, used_slots,
                                        slot_stem, slot_id)) {
                NXLOG_W("mods", "mods: wardrobe/%s: slot limit reached for %s", folder.c_str(), source_model.c_str());
                continue;
            }
            const std::string base_stem = model_dir + "00" + char_code;

            // 1. Locate .wimdo (synced to cache below if .wismt is upgraded so MXMD+0x24 StreamHeader stays in sync).
            const uint64_t wimdo_size = std::filesystem::file_size(wimdo_path, ec);
            if (ec || wimdo_size == 0) continue;
            std::wstring wimdo_host = long_path(wimdo_path.wstring());
            uint64_t serve_wimdo_size = wimdo_size;

            // 2. Mount .wismt (auto-upgrading Switch 1 against the character's matching stock 3.0.1 donor).
            std::filesystem::path wismt_path = wimdo_path;
            wismt_path.replace_extension(".wismt");
            std::string wismt_status = "none";
            if (std::filesystem::is_regular_file(wismt_path, ec)) {
                const uint64_t wismt_size = std::filesystem::file_size(wismt_path, ec);
                std::wstring serve_wismt_host = long_path(wismt_path.wstring());
                uint64_t serve_wismt_size = wismt_size;
                wismt_status = "raw";
                if (!ec && wismt_size >= 0x40) {
                    const auto donors = build_character_wismt_donors(model_dir, source_group, source_stem, base_stem, arh_map);
                    WismtTransplantResult transplant;
                    std::string reject_reason, matched_donor;
                    bool upgraded = false;
                    for (const auto& candidate : donors) {
                        WismtTransplantResult attempt;
                        std::string attempt_reason;
                        if (try_upgrade_ns1_wismt(serve_wismt_host, wismt_size, vanilla_ard, *candidate.second,
                                                  attempt, &attempt_reason, strict)) {
                            transplant = std::move(attempt);
                            matched_donor = candidate.first;
                            upgraded = true;
                            break;
                        }
                        if (reject_reason.empty()) reject_reason = std::move(attempt_reason);
                    }
                    if (upgraded) {
                        const uint64_t tail_bytes = wismt_size - transplant.mod_file_skip;
                        std::vector<uint8_t> mod_tail;
                        if (!tail_bytes || read_host_range(serve_wismt_host, transplant.mod_file_skip, tail_bytes, mod_tail)) {
                            uint64_t cache_hash = 1469598103934665603ull;
                            for (wchar_t ch : serve_wismt_host) { cache_hash ^= static_cast<uint64_t>(static_cast<uint16_t>(ch)); cache_hash *= 1099511628211ull; }
                            for (unsigned char ch : matched_donor) { cache_hash ^= ch; cache_hash *= 1099511628211ull; }
                            cache_hash ^= wismt_size ^ (strict ? 1ull : 0ull);
                            cache_hash *= 1099511628211ull;
                            char cache_name[80];
                            std::snprintf(cache_name, sizeof cache_name, "%016llx.wismt",
                                          static_cast<unsigned long long>(cache_hash));
                            const std::filesystem::path cached_wismt = cache / cache_name;
                            if (write_cached_file(cached_wismt, transplant.prefix.data(), transplant.prefix.size(),
                                                  tail_bytes ? mod_tail.data() : nullptr, tail_bytes)) {
                                // Both files or neither, as above.
                                if (sync_wimdo_to_cache(wimdo_host, transplant, cache_hash, cache,
                                                        wimdo_host, serve_wimdo_size)) {
                                    serve_wismt_host = long_path(cached_wismt.wstring());
                                    serve_wismt_size = transplant.prefix.size() + tail_bytes;
                                    wismt_status = "ns2(" + std::to_string(transplant.shader_count) + " shd)";
                                } else {
                                    wismt_status = "kept(its .wimdo could not be updated)";
                                }
                            }
                        }
                    } else if (!reject_reason.empty()) {
                        if (reject_reason.rfind("already ns2 ", 0) == 0) {
                            wismt_status = "raw(" + reject_reason.substr(8) + ")";
                        } else {
                            wismt_status = "kept(" + reject_reason + ")";
                        }
                    }
                }
                insert_virtual_file(root, "model/" + slot_id + ".wismt", serve_wismt_host, serve_wismt_size);
            }
            insert_virtual_file(root, "model/" + slot_id + ".wimdo", wimdo_host, serve_wimdo_size);

            // 3. Mount .arc: use mod's own if present, else extract stock .arc from bf2.ard, then normalize SAR1 TOC.
            std::vector<uint8_t> arc_bytes;
            std::filesystem::path arc_path = wimdo_path;
            arc_path.replace_extension(".arc");
            bool arc_ok = false;
            if (std::filesystem::is_regular_file(arc_path, ec)) {
                read_whole_host_file(long_path(arc_path.wstring()), arc_bytes);
            } else {
                const std::string source_arc_key = "model/" + model_dir + "/" + source_stem + ".arc";
                const std::string base_arc_key = "model/" + model_dir + "/" + base_stem + ".arc";
                if (auto it = arh_map.find(source_arc_key); it != arh_map.end())
                    extract_ard_file(vanilla_ard, it->second, arc_bytes);
                else if (source_group < 20) {
                    if (auto it2 = arh_map.find(base_arc_key); it2 != arh_map.end())
                        extract_ard_file(vanilla_ard, it2->second, arc_bytes);
                }
            }
            if (!arc_bytes.empty()) {
                normalize_arc_bytes(arc_bytes, slot_stem);
                uint64_t arc_hash = 1469598103934665603ull;
                for (unsigned char ch : folder) { arc_hash ^= ch; arc_hash *= 1099511628211ull; }
                for (unsigned char ch : slot_stem) { arc_hash ^= ch; arc_hash *= 1099511628211ull; }
                arc_hash ^= arc_bytes.size();
                arc_hash *= 1099511628211ull;
                char cache_name[80];
                std::snprintf(cache_name, sizeof cache_name, "%016llx.arc", static_cast<unsigned long long>(arc_hash));
                const std::filesystem::path cached_arc = cache / cache_name;
                if (write_cached_file(cached_arc, arc_bytes.data(), arc_bytes.size())) {
                    insert_virtual_file(root, "model/" + slot_id + ".arc", long_path(cached_arc.wstring()),
                                        arc_bytes.size());
                    arc_ok = true;
                }
            }
            if (!arc_ok) {
                NXLOG_W("mods", "mods: wardrobe: '%s' (%s) could not mount .arc (will T-pose)", folder.c_str(),
                        slot_id.c_str());
            }

            g_wardrobe_mods.push_back({source_model, slot_id, folder});
            ++mounted;
            NXLOG_I("mods", "mods: wardrobe: '%s' (source %s/%s) -> slot %s [wismt=%s, arc=%s]", folder.c_str(),
                    model_dir.c_str(), source_stem.c_str(), slot_id.c_str(), wismt_status.c_str(),
                    arc_ok ? "ok" : "MISSING");
        }
    }
    if (mounted) NXLOG_I("mods", "mods: wardrobe: %u drop-in costume(s) mounted from %s", mounted, wdir.string().c_str());
}

std::string normalize_rel_key(std::string rel) {
    for (char& c : rel) {
        if (c == '\\') c = '/';
        else c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    while (!rel.empty() && rel[0] == '/') rel.erase(rel.begin());
    return rel;
}

// Composes multiple mod bf2.arh files over the vanilla bf2.arh so entries repointed into each mod's append.bin
// are relocated by that mod's tail_base without colliding at +0. Priority runs lowest -> highest (last writer wins).
bool compose_arh_layers(const std::wstring& vanilla_arh, uint64_t ard_real_size,
                        const std::vector<ArhLayer>& layers, std::vector<uint8_t>& merged) {
    auto get32 = [](const uint8_t* p) -> uint32_t {
        return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
    };
    auto get64 = [&](const uint8_t* p) -> uint64_t {
        return uint64_t(get32(p)) | (uint64_t(get32(p + 4)) << 32);
    };
    std::vector<uint8_t> base;
    if (!read_whole_host_file(vanilla_arh, base) || base.size() < 0x24 || std::memcmp(base.data(), "arh1", 4) != 0)
        return false;
    const uint32_t ent_off = get32(base.data() + 0x1C);
    const uint32_t ent_count = get32(base.data() + 0x20);
    if (static_cast<uint64_t>(ent_off) + static_cast<uint64_t>(ent_count) * 24 > base.size()) return false;

    merged = base;
    for (const ArhLayer& layer : layers) {
        std::vector<uint8_t> mod_arh;
        if (!read_whole_host_file(layer.path, mod_arh) || mod_arh.size() != base.size() ||
            std::memcmp(mod_arh.data(), "arh1", 4) != 0) {
            NXLOG_W("mods", "mods: skipping incompatible bf2.arh from %s", layer.owner.c_str());
            continue;
        }
        uint32_t applied_entries = 0;
        for (uint32_t i = 0; i < ent_count; ++i) {
            const size_t pos = static_cast<size_t>(ent_off) + static_cast<size_t>(i) * 24;
            if (std::memcmp(mod_arh.data() + pos, base.data() + pos, 24) == 0) continue;
            std::memcpy(merged.data() + pos, mod_arh.data() + pos, 24);
            uint64_t off = get64(mod_arh.data() + pos);
            if (layer.has_tail && layer.tail_base > 0 && off >= ard_real_size) {
                off += layer.tail_base;
                for (int b = 0; b < 8; ++b) merged[pos + b] = static_cast<uint8_t>(off >> (8 * b));
            }
            applied_entries++;
        }
        NXLOG_I("mods", "mods: bf2.arh merged %u entry change(s) from %s (tail_base=+0x%llx)",
                applied_entries, layer.owner.c_str(), static_cast<unsigned long long>(layer.tail_base));
    }
    return true;
}

bool read_file(const std::wstring& path, uint64_t at, uint8_t* dst, uint64_t len) {
    const auto f = romfs::HostFile::open(path);
    return f && f->read(at, dst, len);
}

// The main archive with the mods' records in place of its own and their data after its end.
//
// A .rec is the record the game expects (header + zlib padded to the original size), made beforehand. The game asks for 0x30 bytes at a
// record's offset, then for the size it read from that header, and both come from the same .rec at the same relative offsets.
class ArdSource final : public romfs::Source {
public:
    ArdSource(std::shared_ptr<const romfs::Source> base, uint64_t real_size, std::map<std::string, std::wstring> recs,
              std::map<uint64_t, ArdRec> prebound, std::vector<TailSlice> tails, uint64_t tail_size)
        : base_(std::move(base)), real_size_(real_size), recs_(std::move(recs)), at_(std::move(prebound)), tails_(std::move(tails)),
          tail_size_(tail_size) {}

    bool read(uint64_t off, void* out, uint64_t len) const override {
        uint8_t* dst = static_cast<uint8_t*>(out);
        if (off < real_size_) {
            const uint64_t n = std::min(len, real_size_ - off);
            if (!serve_ard(off, dst, n) && !base_->read(off, dst, n)) return false;
            off += n, dst += n, len -= n;
        }
        return len == 0 || read_tail(off - real_size_, dst, len);
    }

private:
    static constexpr uint64_t kArdHeader = 0x30;

    bool read_stored_xbc1(const TailSlice& sl, uint64_t at, uint8_t* dst, uint64_t len) const {
        if (at > sl.size || len > sl.size - at) return false;
        const uint64_t blocks = (sl.raw_size == 0) ? 1ull : ((sl.raw_size + 65534ull) / 65535ull);
        const uint64_t blocks_start = 0x32ull;
        const uint64_t trailer_start = blocks_start + blocks * 5ull + sl.raw_size;
        const uint8_t zhdr[2] = {0x78, 0x01};
        const uint8_t trailer[4] = {
            static_cast<uint8_t>((sl.adler32 >> 24) & 0xFFu),
            static_cast<uint8_t>((sl.adler32 >> 16) & 0xFFu),
            static_cast<uint8_t>((sl.adler32 >> 8) & 0xFFu),
            static_cast<uint8_t>(sl.adler32 & 0xFFu),
        };
        while (len > 0) {
            if (at < 0x30ull) {
                const uint64_t n = std::min<uint64_t>(len, 0x30ull - at);
                std::memcpy(dst, sl.xbc1_hdr.data() + at, static_cast<size_t>(n));
                dst += n; at += n; len -= n;
            } else if (at < blocks_start) {
                const uint64_t n = std::min(len, blocks_start - at);
                std::memcpy(dst, zhdr + (at - 0x30ull), static_cast<size_t>(n));
                dst += n; at += n; len -= n;
            } else if (at < trailer_start) {
                const uint64_t rel = at - blocks_start;
                constexpr uint64_t kFullBlock = 5ull + 65535ull;
                const uint64_t bi = std::min<uint64_t>(rel / kFullBlock, blocks - 1ull);
                const uint64_t b_start = bi * kFullBlock;
                const uint64_t raw_off = bi * 65535ull;
                const uint16_t blen = static_cast<uint16_t>(std::min<uint64_t>(65535ull, sl.raw_size - raw_off));
                const uint16_t nlen = static_cast<uint16_t>(~blen);
                const uint8_t bhdr[5] = {
                    static_cast<uint8_t>((bi + 1ull == blocks) ? 0x01u : 0x00u),
                    static_cast<uint8_t>(blen & 0xFFu), static_cast<uint8_t>(blen >> 8),
                    static_cast<uint8_t>(nlen & 0xFFu), static_cast<uint8_t>(nlen >> 8),
                };
                const uint64_t in_b = rel - b_start;
                if (in_b < 5ull) {
                    const uint64_t n = std::min<uint64_t>(len, 5ull - in_b);
                    std::memcpy(dst, bhdr + in_b, static_cast<size_t>(n));
                    dst += n; at += n; len -= n;
                } else {
                    const uint64_t in_data = in_b - 5ull;
                    const uint64_t n = std::min(len, static_cast<uint64_t>(blen) - in_data);
                    if (!read_file(sl.path, raw_off + in_data, dst, n)) return false;
                    dst += n; at += n; len -= n;
                }
            } else {
                const uint64_t n = std::min(len, sl.size - at);
                std::memcpy(dst, trailer + (at - trailer_start), static_cast<size_t>(n));
                dst += n; at += n; len -= n;
            }
        }
        return true;
    }

    bool read_prefix_and_file(const TailSlice& sl, uint64_t at, uint8_t* dst, uint64_t len) const {
        if (at > sl.size || len > sl.size - at) return false;
        const uint64_t pfx_sz = sl.prefix.size();
        if (at < pfx_sz) {
            const uint64_t n = std::min(len, pfx_sz - at);
            std::memcpy(dst, sl.prefix.data() + at, static_cast<size_t>(n));
            dst += n;
            at += n;
            len -= n;
        }
        if (len > 0) {
            const uint64_t file_at = sl.file_skip + (at - pfx_sz);
            if (!read_file(sl.path, file_at, dst, len)) return false;
        }
        return true;
    }

    bool read_tail(uint64_t at, uint8_t* dst, uint64_t len) const {
        if (at > tail_size_ || len > tail_size_ - at || tails_.empty()) return false;
        // Which mod a tail read belongs to is the first thing you want when an override renders wrong, so the log
        // names the owner. Capped per process: one model is read in dozens of pieces.
        static std::atomic<uint32_t> tail_logged{0};
        const bool note = tail_logged.fetch_add(1, std::memory_order_relaxed) < 64;
        const uint64_t start_at = at;
        const uint64_t start_len = len;
        bool noted = false;
        while (len > 0) {
            auto it = std::upper_bound(tails_.begin(), tails_.end(), at,
                                       [](uint64_t v, const TailSlice& s) { return v < s.offset; });
            if (it == tails_.begin()) return false;
            --it;
            const uint64_t in_slice = at - it->offset;
            if (in_slice >= it->size) return false;
            if (note && !noted) {
                noted = true;
                NXLOG_I("mods", "mods: ard: tail read at +0x%llx, %llu byte(s) from %s",
                        static_cast<unsigned long long>(start_at), static_cast<unsigned long long>(start_len),
                        it->owner.c_str());
            }
            const uint64_t chunk = std::min(len, it->size - in_slice);
            bool ok = false;
            if (it->kind == TailSlice::Kind::StoredXbc1) ok = read_stored_xbc1(*it, in_slice, dst, chunk);
            else if (it->kind == TailSlice::Kind::PrefixAndFile) ok = read_prefix_and_file(*it, in_slice, dst, chunk);
            else ok = read_file(it->path, in_slice, dst, chunk);
            if (!ok) return false;
            dst += chunk;
            at += chunk;
            len -= chunk;
        }
        return true;
    }

    bool serve_ard(uint64_t off, uint8_t* dst, uint64_t len) const {
        if (recs_.empty()) return false;
        std::wstring hit_path;
        uint64_t hit_rel = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = at_.upper_bound(off);
            if (it != at_.begin()) {
                --it;
                const uint64_t rel = off - it->first;
                if (rel < it->second.size && rel + len <= it->second.size) {
                    hit_path = it->second.path;
                    hit_rel = rel;
                }
            }
        }
        if (!hit_path.empty()) return read_file(hit_path, hit_rel, dst, len);
        uint8_t hdr[kArdHeader];
        if (off > real_size_ || real_size_ - off < kArdHeader || !base_->read(off, hdr, kArdHeader)) return false;
        if (std::memcmp(hdr, "xbc1", 4) != 0) return false;
        std::string name;
        for (size_t i = 0x14; i < kArdHeader && hdr[i] != 0; ++i) name.push_back(static_cast<char>(hdr[i]));
        std::string low = name;
        for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        auto it = recs_.find(low);
        if (it == recs_.end()) return false;
        const auto file = romfs::HostFile::open(it->second);
        if (!file || !file->read(0, dst, len)) return false;
        const ArdRec hit{it->second, file->size()};
        {
            std::lock_guard<std::mutex> lk(mu_);
            at_[off] = hit;
        }
        static std::atomic<uint32_t> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 200)
            NXLOG_I("mods", "mods: ard: %s served from a mod record", name.c_str());
        return true;
    }

    std::shared_ptr<const romfs::Source> base_;
    uint64_t real_size_ = 0;                        // the archive on disk
    std::map<std::string, std::wstring> recs_;      // lower-case logical name -> .rec
    mutable std::map<uint64_t, ArdRec> at_;         // record offset -> .rec, known beforehand or learned when its header is read
    mutable std::mutex mu_;                         // guards at_
    std::vector<TailSlice> tails_;                  // sorted by .offset
    uint64_t tail_size_ = 0;
};

// Any file with some of its bytes replaced.
class SplicedSource final : public romfs::Source {
public:
    SplicedSource(std::shared_ptr<const romfs::Source> base, std::vector<Splice> splices) : base_(std::move(base)), splices_(std::move(splices)) {}
    bool read(uint64_t off, void* out, uint64_t len) const override {
        if (!base_->read(off, out, len)) return false;
        for (const Splice& sp : splices_) {
            const uint64_t a = std::max(sp.off, off), b = std::min<uint64_t>(sp.off + sp.data.size(), off + len);
            if (a >= b) continue;
            std::memcpy(static_cast<uint8_t*>(out) + (a - off), sp.data.data() + (a - sp.off), b - a);
            static std::atomic<uint32_t> logged{0};
            if (logged.fetch_add(1, std::memory_order_relaxed) < 16)
                NXLOG_I("mods", "mods: splice from %s served at %s+0x%llx", sp.owner.c_str(), sp.archive_path.c_str(), static_cast<unsigned long long>(a));
        }
        return true;
    }

private:
    std::shared_ptr<const romfs::Source> base_;
    std::vector<Splice> splices_;                   // lowest -> highest priority
};

// The .rec files of an option layer the player chose. They come before the mod's own .ard folder, which wins.
void read_layer_recs(const std::filesystem::path& layer, ModsResult& out) {
    std::error_code ec;
    const std::filesystem::path dir = layer / ".ard";
    if (!std::filesystem::is_directory(dir, ec)) return;
    for (std::filesystem::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        std::string rel;
        if (!to_utf8(it->path().lexically_relative(dir).wstring(), rel) || rel.size() < 5 || !rel.ends_with(".rec")) continue;
        rel.resize(rel.size() - 4);
        out.recs[normalize_rel_key(std::move(rel))] = long_path(it->path().wstring());
    }
}

void read_mod(const romfs::Mod& mod, ModsResult& out) {
    for (const std::filesystem::path& layer : mod.layers) read_layer_recs(layer, out);
    uint64_t this_tail_base = 0;
    bool this_has_tail = false;
    std::error_code rec_ec;
    const std::filesystem::path recs_dir = mod.dir / ".ard";
    if (std::filesystem::is_directory(recs_dir, rec_ec)) {
        size_t before = out.recs.size();
        for (std::filesystem::recursive_directory_iterator it(recs_dir, rec_ec), end; !rec_ec && it != end; it.increment(rec_ec)) {
            if (!it->is_regular_file(rec_ec)) continue;
            std::string rel;
            if (!to_utf8(it->path().lexically_relative(recs_dir).wstring(), rel)) continue;
            if (rel.size() < 5 || rel.compare(rel.size() - 4, 4, ".rec") != 0) continue;
            rel.resize(rel.size() - 4);
            out.recs[normalize_rel_key(std::move(rel))] = long_path(it->path().wstring());
        }
        NXLOG_I("mods", "mods: %s: %zu archive record(s)", mod.name.c_str(), out.recs.size() - before);
        // <mod>/.ard/<archive>/<hex offset>.bin splices
        std::error_code sp_ec;
        for (std::filesystem::directory_iterator ai(recs_dir, sp_ec), aend; !sp_ec && ai != aend; ai.increment(sp_ec)) {
            if (!ai->is_directory(sp_ec)) continue;
            std::string arch;
            if (!to_utf8(ai->path().filename().wstring(), arch) || arch.empty() || arch[0] == '.') continue;
            for (std::filesystem::directory_iterator bi(ai->path(), sp_ec), bend; !sp_ec && bi != bend; bi.increment(sp_ec)) {
                if (!bi->is_regular_file(sp_ec)) continue;
                std::string fn;
                if (!to_utf8(bi->path().filename().wstring(), fn) || fn.size() < 5 || fn.compare(fn.size() - 4, 4, ".bin") != 0) continue;
                std::string hex = fn.substr(0, fn.size() - 4);
                if (hex.size() > 2 && hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) hex = hex.substr(2);
                char* endp = nullptr;
                const unsigned long long at = std::strtoull(hex.c_str(), &endp, 16);
                if (hex.empty() || !endp || *endp != 0) {
                    NXLOG_W("mods", "mods: %s: splice %s/%s is not named <hex offset>.bin: skipped", mod.name.c_str(), arch.c_str(), fn.c_str());
                    continue;
                }
                Splice sp;
                sp.archive_path = "/" + arch + ".ard";
                sp.off = at;
                sp.owner = mod.name;
                const uint64_t fsz = std::filesystem::file_size(bi->path(), sp_ec);
                if (sp_ec || fsz == 0 || fsz > kMaxSpliceBytes || !read_whole_host_file(long_path(bi->path().wstring()), sp.data)) {
                    NXLOG_W("mods", "mods: %s: cannot use splice %s/%s", mod.name.c_str(), arch.c_str(), fn.c_str());
                    sp_ec.clear();
                    continue;
                }
                NXLOG_I("mods", "mods: %s: splice %s.ard +0x%llx, %zu byte(s)", mod.name.c_str(), arch.c_str(), at, sp.data.size());
                out.splices.push_back(std::move(sp));
            }
        }
        std::error_code tail_ec;
        const std::filesystem::path tail = recs_dir / "append.bin";
        if (std::filesystem::is_regular_file(tail, tail_ec)) {
            const uint64_t sz = std::filesystem::file_size(tail, tail_ec);
            if (!tail_ec && sz > 0) {
                this_tail_base = out.tail_size;
                this_has_tail = true;
                TailSlice sl;
                sl.kind = TailSlice::Kind::RawFile;
                sl.path = long_path(tail.wstring());
                sl.offset = this_tail_base;
                sl.size = sz;
                sl.owner = mod.name;
                out.tails.push_back(std::move(sl));
                out.tail_size += sz;
                NXLOG_I("mods", "mods: %s: %llu byte(s) appended after the archive (+0x%llx)",
                        mod.name.c_str(), static_cast<unsigned long long>(sz), static_cast<unsigned long long>(this_tail_base));
            }
        }
    }
    if (mod.romfs.empty()) return;
    std::error_code ec;
    for (const char* index : {"bf2.arh", "bf3.arh"}) {
        const std::filesystem::path p = mod.romfs / index;
        if (!std::filesystem::is_regular_file(p, ec)) continue;
        out.arh_layers.push_back(ArhLayer{long_path(p.wstring()), this_tail_base, this_has_tail, mod.name});
        break;
    }
}

std::shared_ptr<const romfs::Source> source_of(const Node& n) { return n.source ? n.source : romfs::HostFile::open(n.host); }

void apply_splices(Node& root, std::vector<Splice>& splices) {
    std::map<Node*, std::vector<Splice>> by_file;
    for (Splice& sp : splices) {
        Node* n = find_kid(root, sp.archive_path.substr(1));
        if (!n || n->is_dir) {
            NXLOG_W("mods", "mods: %s: splice target %s is not in the romfs: skipped", sp.owner.c_str(), sp.archive_path.c_str());
        } else if (sp.off > n->size || sp.data.size() > n->size - sp.off) {
            NXLOG_W("mods", "mods: %s: splice at %s+0x%llx runs past the file: skipped", sp.owner.c_str(), sp.archive_path.c_str(),
                    static_cast<unsigned long long>(sp.off));
        } else {
            by_file[n].push_back(std::move(sp));
        }
    }
    for (auto& [n, list] : by_file)
        if (auto base = source_of(*n)) n->source = std::make_shared<SplicedSource>(std::move(base), std::move(list));
}

void apply(romfs::Build& b) {
    Node& root = b.root;
    ModsResult mr;
    if (b.is_game) g_costume_mods.clear();
    for (const auto& [key, file] : b.files) record_costume_mod(key, file.owner);
    for (const romfs::Mod& mod : b.mods) read_mod(mod, mr);
    if (!mr.recs.empty()) NXLOG_I("mods", "mods: %zu archive record(s) from .ard folders", mr.recs.size());

    // The index and data as the game shipped them: a mod may have replaced the index in the tree.
    std::wstring vanilla_arh, vanilla_ard;
    uint64_t vanilla_ard_size = 0;
    Node* arh_node = nullptr;
    Node* ard_node = nullptr;
    for (Node& k : root.kids) {
        if (k.is_dir) continue;
        std::error_code ec;
        const std::filesystem::path disk = b.game / k.name;
        if (is_main_arh(k.name)) {
            arh_node = &k;
            if (std::filesystem::is_regular_file(disk, ec)) vanilla_arh = long_path(disk.wstring());
        } else if (is_main_ard(k.name)) {
            ard_node = &k;
            const uint64_t size = std::filesystem::file_size(disk, ec);
            if (!ec) vanilla_ard = long_path(disk.wstring()), vanilla_ard_size = size;
        }
    }
    std::map<uint64_t, ArdRec> prebound;            // record offset -> .rec

    // Decode vanilla bf2.arh once when we have .rec overrides, multiple arh layers, loose romfs files, or drop-in wardrobe mods.
    std::vector<uint8_t> arh_blob;
    bool arh_blob_dirty = false;
    std::map<std::string, ArhEntryInfo> arh_map;
    std::map<std::string, ArhEntryInfo> stock_map;      // the index as shipped, when mods bring their own: offsets into the .ard on disk
    const bool any_wardrobe = has_wardrobe_mods();
    if (!vanilla_arh.empty() && vanilla_ard_size > 0 &&
        (!mr.recs.empty() || !b.files.empty() || mr.arh_layers.size() > 1 || any_wardrobe)) {
        if (!mr.arh_layers.empty()) {
            if (compose_arh_layers(vanilla_arh, vanilla_ard_size, mr.arh_layers, arh_blob)) {
                arh_blob_dirty = (mr.arh_layers.size() > 1);
            }
        } else {
            read_whole_host_file(vanilla_arh, arh_blob);
        }
        if (!arh_blob.empty()) {
            arh_map = decode_arh_path_map(arh_blob);
            std::vector<uint8_t> stock_blob;
            if (!mr.arh_layers.empty() && read_whole_host_file(vanilla_arh, stock_blob)) stock_map = decode_arh_path_map(stock_blob);
        }
    }
    const std::map<std::string, ArhEntryInfo>& donors = mr.arh_layers.empty() ? arh_map : stock_map;

    // M2 (.ard/*.rec): pre-bind full logical paths directly to their bf2.arh offsets, and warn on unmatched .rec.
    if (!mr.recs.empty() && !arh_map.empty()) {
        std::map<std::string, std::wstring> extra_basenames;
        for (const auto& kv : mr.recs) {
            auto hit = arh_map.find(kv.first);
            if (hit != arh_map.end()) {
                std::error_code sz_ec;
                const uint64_t sz = std::filesystem::file_size(std::filesystem::path(kv.second), sz_ec);
                if (!sz_ec && sz > 0) {
                    prebound[hit->second.offset] = ArdRec{kv.second, sz};
                    NXLOG_I("mods", "mods: .ard/%s.rec bound to bf2.ard offset 0x%llx (%llu bytes)",
                            kv.first.c_str(), static_cast<unsigned long long>(hit->second.offset),
                            static_cast<unsigned long long>(sz));
                    continue;
                }
            }
            // Check if basename matches any entry (legacy flat .ard/<name>.rec)
            const size_t slash = kv.first.rfind('/');
            const std::string base = (slash == std::string::npos) ? kv.first : kv.first.substr(slash + 1);
            bool base_matched = false;
            for (const auto& ae : arh_map) {
                const size_t s2 = ae.first.rfind('/');
                const std::string b2 = (s2 == std::string::npos) ? ae.first : ae.first.substr(s2 + 1);
                if (b2 == base) { base_matched = true; break; }
            }
            if (base_matched && slash != std::string::npos) {
                extra_basenames[base] = kv.second;
            } else if (!base_matched) {
                NXLOG_W("mods", "mods: .ard/%s.rec matched no entry in bf2.arh (check path or game version)",
                        kv.first.c_str());
            }
        }
        for (auto& kv : extra_basenames) mr.recs.emplace(kv.first, std::move(kv.second));
    }

    // M2c (issue #71): loose romfs/<path> files that match a bf2.arh entry automatically override that bf2.ard
    // record via the virtual tail (no manual ard_pack or conflicting bf2.arh needed).
    if (!b.files.empty() && !arh_map.empty() && arh_blob.size() >= 0x24) {
        const uint32_t ent_off = uint32_t(arh_blob[0x1C]) | (uint32_t(arh_blob[0x1D]) << 8) |
                                 (uint32_t(arh_blob[0x1E]) << 16) | (uint32_t(arh_blob[0x1F]) << 24);
        auto put32 = [&](size_t pos, uint32_t v) {
            arh_blob[pos + 0] = static_cast<uint8_t>(v & 0xFFu);
            arh_blob[pos + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
            arh_blob[pos + 2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
            arh_blob[pos + 3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
        };
        auto put64 = [&](size_t pos, uint64_t v) {
            put32(pos, static_cast<uint32_t>(v & 0xFFFFFFFFull));
            put32(pos + 4, static_cast<uint32_t>(v >> 32));
        };
        // Order .wismt entries before .wimdo entries so any NS1->NS2 shader upgrade can sync its sibling
        // .wimdo's embedded StreamHeader (MXMD+0x24) before the .wimdo is packed into bf2.ard.
        std::vector<const std::pair<const std::string, ModFile>*> ordered_loose;
        ordered_loose.reserve(b.files.size());
        for (const auto& kv : b.files)
            if (!is_main_arh(kv.first) && !is_main_ard(kv.first)) ordered_loose.push_back(&kv);
        std::stable_partition(ordered_loose.begin(), ordered_loose.end(), [](const auto* entry) {
            return entry->first.size() > 6 && entry->first.compare(entry->first.size() - 6, 6, ".wismt") == 0;
        });
        std::error_code m2c_ec;
        const std::filesystem::path m2c_cache = std::filesystem::current_path(m2c_ec) / ".ns2_wismt_cache";
        std::filesystem::create_directories(m2c_cache, m2c_ec);
        std::map<std::string, std::pair<std::wstring, uint64_t>> synced_wimdos;

        for (const auto* kv_ptr : ordered_loose) {
            const auto& kv = *kv_ptr;
            if (mr.recs.count(kv.first)) continue;   // explicit .rec takes precedence
            auto hit = arh_map.find(kv.first);
            if (hit == arh_map.end()) continue;
            const ArhEntryInfo& ent = hit->second;
            ModFile lf = kv.second;
            if (auto sw = synced_wimdos.find(kv.first); sw != synced_wimdos.end()) {
                lf.path = sw->second.first;
                lf.size = sw->second.second;
            }
            if (lf.size > 0xFFFFFFFFull) continue;
            uint32_t adler = 1;
            uint8_t first4[4] = {};
            if (!compute_file_adler32(lf.path, &adler, first4)) continue;

            TailSlice sl;
            sl.path = lf.path;
            sl.offset = mr.tail_size;
            sl.owner = lf.owner;
            uint32_t new_comp = 0;
            uint32_t new_unc = static_cast<uint32_t>(lf.size);
            const bool raw_entry = (ent.flags == 0) || (std::memcmp(first4, "xbc1", 4) == 0);
            const char* mode_tag = raw_entry ? "raw" : "xbc1-stored";
            if (raw_entry) {
                const bool is_drsm_wismt = (ent.flags == 0) && !vanilla_ard.empty() &&
                                           kv.first.size() > 6 &&
                                           kv.first.compare(kv.first.size() - 6, 6, ".wismt") == 0 &&
                                           std::memcmp(first4, "DRSM", 4) == 0;
                // [mods] wismt_strict = 0 (default on) swaps shaders on the shader count alone; on, a .wismt whose
                // shader table does not line up name-for-name with the 3.0.1 one keeps its own shaders instead.
                static const bool wismt_strict = config_get_bool("mods", "wismt_strict", true);
                // [mods] wismt_donor: graft against another stock identity when the basename match is wrong.
                const auto stock = donors.find(kv.first);
                const ArhEntryInfo* const own_ent = stock != donors.end() ? &stock->second : &ent;
                const ArhEntryInfo* donor_ent = own_ent;
                if (is_drsm_wismt) {
                    const auto& dn = wismt_donors();
                    if (auto it = dn.find(kv.first); it != dn.end()) {
                        if (auto dh = donors.find(it->second); dh != donors.end() && dh->second.flags == 0) {
                            donor_ent = &dh->second;
                        } else {
                            NXLOG_W("mods", "mods: %s: wismt_donor target %s not in bf2.arh; using same-basename donor",
                                    lf.owner.c_str(), it->second.c_str());
                        }
                    }
                }
                WismtTransplantResult tr;
                std::string tr_reason;
                if (is_drsm_wismt && donor_ent != own_ent) {
                    NXLOG_I("mods", "mods: %s: wismt_donor grafts %s against %s",
                            lf.owner.c_str(), kv.first.c_str(), wismt_donors().at(kv.first).c_str());
                }
                if (is_drsm_wismt &&
                    try_upgrade_ns1_wismt(lf.path, lf.size, vanilla_ard, *donor_ent, tr, &tr_reason, wismt_strict)) {
                    const uint64_t tail_bytes = lf.size - tr.mod_file_skip;
                    const uint64_t new_total = tr.prefix.size() + tail_bytes;
                    if (new_total <= 0xFFFFFFFFull) {
                        sl.kind = TailSlice::Kind::PrefixAndFile;
                        sl.file_skip = tr.mod_file_skip;
                        sl.size = new_total;
                        new_comp = static_cast<uint32_t>(new_total);
                        new_unc = static_cast<uint32_t>(new_total);
                        mode_tag = "ns1->ns2-spch";
                        NXLOG_I("mods",
                                "mods: %s: upgraded NS1 wismt %s shaders from stock 3.0.1 "
                                "(%u shaders, %u names only the 3.0.1 build declares, %u only the mod's)",
                                lf.owner.c_str(), kv.first.c_str(), tr.shader_count, tr.iface.stock_only,
                                tr.iface.mod_only);
                        const std::string sib_wimdo = kv.first.substr(0, kv.first.size() - 6) + ".wimdo";
                        if (auto wit = b.files.find(sib_wimdo); wit != b.files.end()) {
                            uint64_t cache_hash = 1469598103934665603ull;
                            for (wchar_t ch : lf.path) { cache_hash ^= static_cast<uint64_t>(static_cast<uint16_t>(ch)); cache_hash *= 1099511628211ull; }
                            for (unsigned char ch : kv.first) { cache_hash ^= ch; cache_hash *= 1099511628211ull; }
                            cache_hash ^= lf.size ^ (wismt_strict ? 1ull : 0ull);
                            cache_hash *= 1099511628211ull;
                            std::wstring synced_host;
                            uint64_t synced_size = 0;
                            if (sync_wimdo_to_cache(wit->second.path, tr, cache_hash, m2c_cache,
                                                    synced_host, synced_size)) {
                                synced_wimdos[sib_wimdo] = {std::move(synced_host), synced_size};
                            }
                        }
                        sl.prefix = std::move(tr.prefix);       // last: the .wimdo is updated from it
                    }
                } else if (is_drsm_wismt) {
                    NXLOG_W("mods", "mods: %s: kept the mod's own shaders in %s (%s; %u shaders looked at)",
                            lf.owner.c_str(), kv.first.c_str(),
                            tr_reason.empty() ? "not a Switch 1 wismt we can upgrade" : tr_reason.c_str(),
                            tr.iface.shader_cnt);
                }
                if (sl.kind == TailSlice::Kind::RawFile) {
                    sl.size = lf.size;
                    new_comp = static_cast<uint32_t>(lf.size);
                }
            } else {
                // Wrap uncompressed loose file as xbc1 + stored-zlib (level 0): zero zlib dependency, zero extra RAM.
                const uint64_t blocks = (lf.size == 0) ? 1ull : ((lf.size + 65534ull) / 65535ull);
                const uint64_t comp64 = 2ull + blocks * 5ull + lf.size + 4ull;
                if (comp64 > 0xFFFFFFFFull) continue;
                new_comp = static_cast<uint32_t>(comp64);
                sl.kind = TailSlice::Kind::StoredXbc1;
                sl.raw_size = lf.size;
                sl.adler32 = adler;
                sl.size = 0x30ull + comp64;
                sl.xbc1_hdr.fill(0);
                std::memcpy(sl.xbc1_hdr.data(), "xbc1", 4);
                auto hdr32 = [&](size_t off, uint32_t v) {
                    sl.xbc1_hdr[off + 0] = static_cast<uint8_t>(v & 0xFFu);
                    sl.xbc1_hdr[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
                    sl.xbc1_hdr[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
                    sl.xbc1_hdr[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
                };
                hdr32(0x04, 1u);
                hdr32(0x08, new_unc);
                hdr32(0x0C, new_comp);
                hdr32(0x10, 0u);
                const size_t sp = kv.first.rfind('/');
                const std::string base = (sp == std::string::npos) ? kv.first : kv.first.substr(sp + 1);
                std::memcpy(sl.xbc1_hdr.data() + 0x14, base.data(), std::min<size_t>(base.size(), 27));
            }
            const uint64_t new_off = vanilla_ard_size + sl.offset;
            const size_t epos = static_cast<size_t>(ent_off) + static_cast<size_t>(ent.idx) * 24;
            if (epos + 24 <= arh_blob.size()) {
                put64(epos + 0, new_off);
                put32(epos + 8, new_comp);
                put32(epos + 12, new_unc);
                mr.tail_size += sl.size;
                mr.tails.push_back(std::move(sl));
                arh_blob_dirty = true;
                NXLOG_I("mods", "mods: %s: loose romfs/%s -> bf2.ard (+0x%llx, %llu bytes, %s)",
                        lf.owner.c_str(), kv.first.c_str(), static_cast<unsigned long long>(new_off),
                        static_cast<unsigned long long>(sl.size), mode_tag);
            }
        }
    }


    if (ard_node && (!mr.recs.empty() || mr.tail_size > 0)) {
        if (auto base = source_of(*ard_node)) {
            if (mr.tail_size > 0)
                NXLOG_I("mods", "mods: %s grown by %llu byte(s) across %zu tail slice(s)", ard_node->name.c_str(),
                        static_cast<unsigned long long>(mr.tail_size), mr.tails.size());
            const uint64_t real = ard_node->size;
            ard_node->source = std::make_shared<ArdSource>(std::move(base), real, std::move(mr.recs), std::move(prebound), std::move(mr.tails), mr.tail_size);
            ard_node->size = real + mr.tail_size;
        }
    } else if (mr.tail_size > 0) {
        NXLOG_W("mods", "mods: append.bin present (%zu slice(s)) but this romfs has no bf2.ard / bf3.ard", mr.tails.size());
    }
    if (arh_node && arh_blob_dirty && !arh_blob.empty()) {
        arh_node->size = arh_blob.size();
        arh_node->source = std::make_shared<romfs::Bytes>(std::move(arh_blob));
    }
    apply_splices(root, mr.splices);        // adds no nodes: the pointers above are done with after this

    // Wardrobe-slot mods add a same-basename model in its own folder (not a stock override); transplant its
    // Switch 1 .wismt against the same-basename 3.0.1 archive entry and normalize its .arc SAR1 TOC so
    // both .skd and .skl resolve cleanly at boot.
    if (!arh_map.empty() && !vanilla_ard.empty()) {
        std::error_code ec;
        const std::filesystem::path cache = std::filesystem::current_path(ec) / ".ns2_wismt_cache";
        if (!ec) std::filesystem::create_directories(cache, ec);
        if (!ec) {
            const bool wismt_strict = config_get_bool("mods", "wismt_strict", true);
            upgrade_slot_wismt_node(root, donors, vanilla_ard, cache, wismt_strict);
            repair_slot_arc_node(root, arh_map, cache);
            apply_wardrobe_mods(root, b.game, donors, vanilla_ard, cache, wismt_strict);
        }
    }
}

}  // namespace

void install_archives() { romfs::install(apply); }
const std::vector<std::pair<std::string, std::string>>& costume_mods() { return g_costume_mods; }
const std::vector<std::array<std::string, 3>>& wardrobe_mods() { return g_wardrobe_mods; }

}  // namespace nxrt::monolith
