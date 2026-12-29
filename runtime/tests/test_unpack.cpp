// SPDX-License-Identifier: GPL-3.0-or-later
// The compressions of program files (src/loader/unpack.cpp). The samples were packed by other programs: data/sample.zbic by kinnay's zbic,
// data/sample.lz4 by the lz4 library (blocks that refer to each other, with checksums). recomp/tests/test_nso_lz4.py reads the same two.
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "../src/loader/unpack.h"
#include "nxrt/module.h"
#include "test_framework.h"
NXTEST_GROUP(unpack)

using namespace nxrt;

namespace {

using Bytes = std::vector<uint8_t>;

Bytes file(const char* name) {
    std::ifstream f(std::string(NXRT_TEST_DATA_DIR) + "/" + name, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(f), {});
}

// What was packed; the same in recomp/tests/test_nso_lz4.py.
Bytes sample() {
    using namespace std::string_literals;
    const std::string words[8] = {"mov"s, "add x0"s, "ldr"s, ", [sp]"s, "\0\0\0"s, "\x1f\x20\x03\xd5"s, "ret\n"s, "b.eq "s};
    Bytes out;
    uint32_t x = 1;
    while (out.size() < 200000) {
        x = (x * 1103515245u + 12345u) & 0x7FFFFFFFu;
        const uint32_t r = x >> 16;
        if (r & 0x18) out.insert(out.end(), words[r & 7].begin(), words[r & 7].end());
        else out.push_back(static_cast<uint8_t>((r >> 5) & 0xFF & (r >> 9 | 0x81)));
    }
    out.resize(200000);
    return out;
}

using Unpack = bool (*)(const uint8_t*, size_t, uint8_t*, size_t);

void check(Unpack unpack, const Bytes& packed) {
    const Bytes want = sample();
    REQUIRE(packed.size() > 1000);
    Bytes got(want.size());
    CHECK(unpack(packed.data(), packed.size(), got.data(), got.size()));
    CHECK(got == want);
    CHECK(!unpack(packed.data(), packed.size(), got.data(), got.size() - 1));
    got.resize(want.size() + 1);
    CHECK(!unpack(packed.data(), packed.size(), got.data(), got.size()));
    // Damaged data is refused or gives other bytes; it never reads or writes outside. Each piece is a copy of its own, so that a memory checker sees it.
    int refused = 0;
    for (size_t n = 0; n < packed.size(); n += 1 + n / 16) {
        const Bytes part(packed.begin(), packed.begin() + static_cast<ptrdiff_t>(n));
        got.assign(want.size(), 0);
        CHECK(!unpack(part.data(), part.size(), got.data(), got.size()));
    }
    uint32_t x = 7;
    for (int i = 0; i < 400; i++) {
        Bytes bad = packed;
        x = x * 1103515245u + 12345u;
        bad[(x >> 8) % (i < 200 ? 400 : bad.size())] ^= static_cast<uint8_t>(1u << (x >> 4 & 7));
        got.assign(want.size(), 0);
        refused += !unpack(bad.data(), bad.size(), got.data(), got.size());
    }
    CHECK(refused > 50);
}

}  // namespace

NXTEST(zbic) { check(unpack::zbic, file("sample.zbic")); }
NXTEST(lz4_frame) { check(unpack::lz4_frame, file("sample.lz4")); }

// A program file with one segment of each kind.
NXTEST(a_program_file_packed_with_zbic) {
    const Bytes packed = file("sample.zbic"), want = sample();
    for (const uint32_t flags : {0x87u, 0x07u}) {                          // with the flag for ZBIC, and by the magic number alone
        Bytes nso(0x100);
        std::memcpy(nso.data(), "NSO0", 4);
        std::memcpy(nso.data() + 12, &flags, 4);
        for (uint32_t i = 0; i < 3; i++) {
            const uint32_t seg[3] = {static_cast<uint32_t>(nso.size()), i * 0x31000, 200000}, size = static_cast<uint32_t>(packed.size());
            std::memcpy(nso.data() + 0x10 + 16 * i, seg, sizeof seg);
            std::memcpy(nso.data() + 0x60 + 4 * i, &size, 4);
            nso.insert(nso.end(), packed.begin(), packed.end());
        }
        LoadOptions opt;
        opt.name = "packed";
        std::string err;
        Module* m = module_load_nso_memory(nso.data(), nso.size(), opt, &err);
        REQUIRE(m != nullptr);
        for (uint64_t i = 0; i < 3; i++) CHECK(std::memcmp(reinterpret_cast<const void*>(m->base() + i * 0x31000), want.data(), want.size()) == 0);
        modules_unload_all();
        nso[0x100 + 6000] ^= 0x40;
        nso[0x100 + 9000] ^= 0x40;
        nso[0x100 + 5] ^= 0x40;
        if (!module_load_nso_memory(nso.data(), nso.size(), opt, &err)) CHECK(err.find("ZBIC") != std::string::npos);
        modules_unload_all();
    }
}
