// SPDX-License-Identifier: GPL-3.0-or-later
// ldr:ro (nxrt/ro.h): which files it takes and with which results it refuses the others, what the module looks like in memory, and that nothing
// of it is left after it was unloaded. Results: https://switchbrew.org/wiki/Error_codes (module 22). examples/modules does the same with
// translated code.
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/dispatch.h"
#include "nxrt/module.h"
#include "nxrt/nxmodule.h"
#include "nxrt/ro.h"
#include "svc_test_util.h"
NXTEST_GROUP(svc_ro)

using namespace nxrt;
using nxsvc::Args;

namespace {

constexpr uint64_t kOne = mem::kNroBase, kTwo = mem::kNroBase + 0x20000;
constexpr uint32_t kAlreadyLoaded = 0x616, kBadNro = 0x816, kBadNrr = 0xC16, kTooManyNrr = 0x1016, kNotAuthorized = 0x1216, kBadAddress = 0x80216,
                   kBadSize = 0x80416, kNotLoaded = 0x80816, kNotRegistered = 0x80A16;

void f_one(::Ctx* c) { c->x[0] = 1; }
void f_two(::Ctx* c) { c->x[0] = 2; }
const FnEntry kFnsOne[] = {{kOne + 0x80, f_one}}, kFnsTwo[] = {{kTwo + 0x80, f_two}};
const NxModule kNxOne = {"nro_one", 1u, kOne, kOne + 0x1000, kFnsOne, 1, nullptr, 0, nullptr, 0, nullptr};
const NxModule kNxTwo = {"nro_two", 2u, kTwo, kTwo + 0x1000, kFnsTwo, 1, nullptr, 0, nullptr, 0, nullptr};
const uint32_t kAbi = kAbiVersion;
const uint64_t kImage = 0x5000;

uint32_t crc(const uint8_t* p, size_t n) {
    uint32_t c = ~0u;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return ~c;
}

// The game's memory: a module file at 0, another at 0x10000, .bss for one at 0x20000, an NRR at 0x30000.
struct Game {
    nxsvc::Env env;
    uint64_t at = mem::alloc_kernel(0x40000);
    std::string id[2];
    uint32_t code[2];
    nxsvc::Session s;

    uint8_t* p(uint64_t off) { return reinterpret_cast<uint8_t*>(at + off); }
    void write_file(int k) {
        uint8_t* f = p(uint64_t(k) * 0x10000);
        std::memset(f, 0, 0x3000);
        const uint32_t head[] = {0x304F524E, 0, 0x3000, 0, 0, 0x1000, 0x1000, 0x1000, 0x2000, 0x1000, 0x2000};       // from 0x10
        std::memcpy(f + 0x10, head, sizeof head);
        std::memset(f + 0x40, 0x11 * (k + 1), 32);
        const uint32_t name[] = {0, 12};
        std::memcpy(f + 0x1000, name, sizeof name);
        std::memcpy(f + 0x1008, "D:\\b\\one.nrs", 12);
        std::memset(f + 0x2000, 0xD0 + k, 0x1000);
    }
    Game() {
        std::memset(p(0), 0, 0x40000);
        for (int k = 0; k < 2; k++) {
            write_file(k);
            code[k] = crc(p(uint64_t(k) * 0x10000), 0x2000);
            for (int i = 0; i < 32; i++) id[k] += k ? "22" : "11";
        }
        std::memcpy(p(0x30000), "NRR0", 4);
        const ro::Nro list[] = {{&kNxOne, &kAbi, id[0].c_str(), &code[0], &kImage}, {&kNxTwo, &kAbi, id[1].c_str(), &code[1], &kImage}};
        CHECK(ro::declare(list, 2));
        s = nxsvc::connect("ldr:ro");
        REQUIRE(s.valid());
    }
    ~Game() {
        services::reset_all();
        CHECK(ro::declare(nullptr, 0));
    }
    nxsvc::Reply map(uint64_t nro, uint64_t size = 0x3000, uint64_t bss = 0x20000, uint64_t bss_size = 0x2000) {
        return s.call(0, Args().with_pid().u64(0).u64(at + nro).u64(size).u64(at + bss).u64(bss_size));
    }
    uint32_t unmap(uint64_t base) { return s.call(1, Args().with_pid().u64(0).u64(base)).result; }
    uint32_t nrr(uint32_t cmd, uint64_t addr, uint64_t size) { return s.call(cmd, Args().with_pid().u64(0).u64(at + addr).u64(size)).result; }
};

}  // namespace

NXTEST(a_module_is_loaded_and_unloaded) {
    Game g;
    CHECK(!mem::reserve_fixed(kOne, 0x10000, "someone else"));             // its place is kept for it
    CHECK(fn_lookup(kOne + 0x80) == nullptr);
    for (int round = 0; round < 2; round++) {
        const nxsvc::Reply r = g.map(0);
        REQUIRE(r.ok());
        CHECK_EQ(r.get<uint64_t>(0), kOne);
        CHECK_EQ(ro::loaded(), 1u);
        CHECK(std::memcmp(reinterpret_cast<void*>(kOne), g.p(0), 0x3000) == 0);
        bool zero = true;
        for (uint64_t a = kOne + 0x3000; a < kOne + 0x5000; a++) zero = zero && *reinterpret_cast<uint8_t*>(a) == 0;
        CHECK(zero);                                                      // the second time too, after the write below
        // as the console's kernel reports it
        const mem::VmInfo text = mem::vm_query(kOne), ro = mem::vm_query(kOne + 0x1000), data = mem::vm_query(kOne + 0x2000);
        CHECK(text.state == 8 && text.perm == 5 && text.size == 0x1000);
        CHECK(ro.state == 8 && ro.perm == 1 && ro.size == 0x1000);
        CHECK(data.state == 9 && data.perm == 3 && data.size == 0x3000);
        std::memset(reinterpret_cast<void*>(kOne + 0x2000), 0xFF, 0x3000);
        ::Ctx c{};
        call_indirect(&c, kOne + 0x80);
        CHECK_EQ(c.x[0], 1u);
        Module* m = module_at(kOne + 0x80);
        CHECK(m && m->name() == "nro_one" && m->nro());
        CHECK_EQ(g.map(0).result, kAlreadyLoaded);

        CHECK_EQ(g.map(0x10000).get<uint64_t>(0), kTwo);                  // and another beside it
        CHECK_EQ(g.unmap(kTwo), 0u);

        CHECK_EQ(g.unmap(kOne), 0u);
        CHECK_EQ(g.unmap(kOne), kNotLoaded);
        CHECK_EQ(ro::loaded(), 0u);
        CHECK(module_at(kOne + 0x80) == nullptr);
        CHECK(nxmodule_at(kOne + 0x80) == nullptr);
        CHECK(fn_lookup(kOne + 0x80) == nullptr);
        CHECK(!mem::is_mapped(kOne, 0x1000));
        CHECK_EQ(mem::vm_query(kOne).state, 0u);
    }
}

// Another file in the place and under the name of one that was unloaded is read anew; the same file is not read twice. Neither shows what was in
// the memory before.
NXTEST(another_file_in_an_old_place) {
    nxsvc::Env env;
    std::vector<uint8_t> f(0x3000);
    const uint32_t head[] = {0x304F524E, 0, 0x3000, 0, 0, 0x1000, 0x1000, 0x1000, 0x2000, 0x1000, 0x2000};
    std::memcpy(f.data() + 0x10, head, sizeof head);
    const uint32_t name[] = {0, 12};
    std::memcpy(f.data() + 0x1000, name, sizeof name);
    REQUIRE(mem::reserve_fixed(kTwo, 0x10000, "modules"));
    LoadOptions opt;
    opt.base = kTwo;
    opt.name = "swap";
    std::string err;
    Module* last = nullptr;
    for (int round = 0; round < 3; round++) {
        f[0x2000] = round == 2 ? 2 : 1;
        REQUIRE(mem::commit(kTwo, 0x5000, mem::Prot::RW));
        std::memset(reinterpret_cast<void*>(kTwo), 0xEE, 0x5000);
        Module* m = module_load_nro_memory(f.data(), f.size(), opt, &err);
        CHECK_MSG(m != nullptr, err);
        if (!m) break;
        CHECK(round == 0 || (m == last) == (round == 1));
        CHECK_EQ(*reinterpret_cast<uint8_t*>(kTwo + 0x2000), f[0x2000]);
        bool zero = true;
        for (uint64_t a = kTwo + 0x3000; a < kTwo + 0x5000; a++) zero = zero && *reinterpret_cast<uint8_t*>(a) == 0;
        CHECK(zero);
        CHECK(module_load_nro_memory(f.data(), f.size(), opt, &err) == nullptr);      // it is there already
        CHECK(module_unload_nro(m));
        last = m;
    }
    mem::release_fixed(kTwo);
}

NXTEST(what_the_console_refuses) {
    Game g;
    CHECK_EQ(g.map(0x800).result, kBadAddress);
    CHECK_EQ(g.map(0, 0).result, kBadSize);
    CHECK_EQ(g.map(0, 0x2800).result, kBadSize);
    CHECK_EQ(g.map(0, 0x3000, 0x20000, 0x800).result, kBadSize);
    CHECK_EQ(g.s.call(0, Args().with_pid().u64(0).u64(0x5000).u64(0x3000).u64(0).u64(0)).result, kBadAddress);      // nothing is there
    CHECK_EQ(g.map(0, 0x2000).result, kBadNro);                           // not the size the file names
    CHECK_EQ(g.map(0, 0x3000, 0x20000, 0x1000).result, kBadNro);
    CHECK_EQ(g.map(0x20000, 0x3000).result, kBadNro);                     // no NRO
    for (uint32_t off : {0x10u, 0x20u, 0x24u, 0x28u, 0x30u, 0x34u}) {
        g.p(off)[1] ^= 0x01;
        CHECK_EQ(g.map(0).result, kBadNro);
        g.write_file(0);
    }
    CHECK_EQ(g.unmap(kOne + 1), kBadAddress);
    CHECK_EQ(g.unmap(kOne), kNotLoaded);
    CHECK_EQ(ro::loaded(), 0u);
}

NXTEST(a_module_nobody_translated_is_named_and_kept) {
    Game g;
    const auto dir = std::filesystem::temp_directory_path() / "nxrt_ro_unknown";
    std::filesystem::remove_all(dir);
    config_set("ro", "save_unknown", dir.string().c_str());
    g.p(0x90)[0] = 1;                                                     // the same module id, other code
    CHECK_EQ(g.map(0).result, kNotAuthorized);
    g.write_file(0);
    g.p(0x1100)[0] = 1;                                                   // other read-only data: the translation knows its tables
    CHECK_EQ(g.map(0).result, kNotAuthorized);
    CHECK_EQ(std::filesystem::file_size(dir / "1111111111111111.nro"), 0x3000u);
    std::ifstream f(dir / "1111111111111111.nro", std::ios::binary);
    std::string got(0x3000, 0);
    f.read(got.data(), 0x3000);
    CHECK(std::memcmp(got.data(), g.p(0), 0x3000) == 0);
    f.close();
    config_set("ro", "save_unknown", "");
    std::filesystem::remove_all(dir);
    g.write_file(0);
    g.p(0x2100)[0] = 1;                                                   // other data is the game's business
    CHECK(g.map(0).ok());
    CHECK_EQ(*reinterpret_cast<uint8_t*>(kOne + 0x2100), 1u);
}

NXTEST(lists_of_allowed_modules) {
    Game g;
    CHECK_EQ(g.nrr(2, 0x30800, 0x1000), kBadAddress);
    CHECK_EQ(g.nrr(2, 0x30000, 0), kBadSize);
    CHECK_EQ(g.nrr(2, 0x31000, 0x1000), kBadNrr);
    CHECK_EQ(g.nrr(3, 0x30000, 0), kNotRegistered);
    CHECK_EQ(g.nrr(2, 0x30000, 0x1000), 0u);
    CHECK_EQ(g.nrr(3, 0x30000, 0), 0u);
    CHECK_EQ(g.nrr(3, 0x30000, 0), kNotRegistered);
    for (int i = 0; i < 64; i++) CHECK_EQ(g.nrr(2, 0x30000, 0x1000), 0u);
    CHECK_EQ(g.nrr(2, 0x30000, 0x1000), kTooManyNrr);
}

NXTEST(a_list_that_cannot_be_used_is_refused) {
    Game g;
    std::string err;
    const uint32_t old_abi = kAbiVersion - 1;
    const ro::Nro stale{&kNxOne, &old_abi, g.id[0].c_str(), &g.code[0], &kImage};
    CHECK(!ro::declare(&stale, 1, &err) && err.find("nro_one") != std::string::npos);
    const NxModule elsewhere = {"nro_far", 1u, 0x7600000000ull, 0x7600001000ull, nullptr, 0, nullptr, 0, nullptr, 0, nullptr};
    const ro::Nro far{&elsewhere, &kAbi, g.id[0].c_str(), &g.code[0], &kImage};
    CHECK(!ro::declare(&far, 1, &err) && err.find("nro_far") != std::string::npos);
}

// The form system version 23 brought: the first page as it is, the rest an LZ4 frame. This one holds its bytes in blocks that are not compressed;
// test_unpack.cpp has real ones.
NXTEST(a_packed_module) {
    constexpr uint64_t kPacked = mem::kNroBase + 0x40000;
    static const NxModule kNxPacked = {"nro_packed", 3u, kPacked, kPacked + 0x1000, nullptr, 0, nullptr, 0, nullptr, 0, nullptr};
    Game g;
    // The image: one page of headers and code, one of read-only data, three of data. In the file: the headers and one block that repeats.
    uint8_t* f = g.p(0x10000);
    std::memset(f, 0, 0x10000);
    const uint32_t head[] = {0x304F524E, 0, 0x2000, 3, 0, 0x1000, 0x1000, 0x1000, 0x2000, 0x3000, 0x2000, 0x80};
    std::memcpy(f + 0x10, head, sizeof head);
    std::memset(f + 0x40, 0x22, 32);
    std::vector<uint8_t> image(f, f + 0x1000);
    const uint8_t frame[] = {0x04, 0x22, 0x4D, 0x18, 0x60, 0x40, 0x82,                       // blocks that are packed on their own, up to 64 KiB
                             0, 0, 0, 0, 0x1F, 0xAB, 1, 0};                                  // one 0xAB, then a match one byte back
    std::memcpy(f + 0x1000, frame, sizeof frame);
    size_t at = 0x1000 + sizeof frame;
    size_t left = 0x4000 - 1 - 5 - 4 - 15;
    for (; left >= 255; left -= 255) f[at++] = 255;
    f[at++] = static_cast<uint8_t>(left);
    f[at++] = 0x50;
    for (int i = 0; i < 5; i++) f[at++] = 0xAB;
    const uint32_t block = static_cast<uint32_t>(at - 0x100B);
    std::memcpy(f + 0x1007, &block, 4);
    at += 4;
    const uint32_t more[] = {0x3041524E, 0, 0, 0, static_cast<uint32_t>(at), 0, 0x20, 0xE0};
    std::memcpy(f + 0x80, more, sizeof more);
    std::memcpy(image.data(), f, 0x1000);
    image.resize(0x5000, 0xAB);
    g.code[1] = crc(image.data(), 0x2000);
    const uint64_t size = 0x7000;
    const ro::Nro list[] = {{&kNxPacked, &kAbi, g.id[1].c_str(), &g.code[1], &size}};
    CHECK(ro::declare(list, 1));

    CHECK_EQ(g.map(0x10000, 0x2000, 0x20000, 0x2000).result, 0x1616u);                       // .bss alone: 11, a .bss size that is not right
    const nxsvc::Reply r = g.map(0x10000, 0x2000, 0x20000, 0x5000);                          // .bss and what the file grows by
    REQUIRE(r.ok());
    CHECK_EQ(r.get<uint64_t>(0), kPacked);
    CHECK(std::memcmp(reinterpret_cast<void*>(kPacked), image.data(), 0x5000) == 0);
    CHECK_EQ(*reinterpret_cast<uint8_t*>(kPacked + 0x6FFF), 0u);
    CHECK_EQ(mem::vm_query(kPacked + 0x2000).size, 0x5000u);
    CHECK_EQ(g.unmap(kPacked), 0u);

    const auto refused = [&](uint32_t where, uint8_t bit) {
        f[where] ^= bit;
        const uint32_t rc = g.map(0x10000, 0x2000, 0x20000, 0x5000).result;
        f[where] ^= bit;
        return rc == kBadNro;
    };
    CHECK(refused(0x1C, 1));                                                                 // no page for the headers
    CHECK(refused(0x80, 1));
    CHECK(refused(0x91, 0x10));                                                              // the packed size is not that of the file
    CHECK(refused(0x98, 1));
    CHECK(refused(0x9C, 1));
    CHECK(refused(0x1000, 1));
    CHECK(refused(0x100D, 2));                                                               // a match from before the start
    CHECK_EQ(ro::loaded(), 0u);
}
