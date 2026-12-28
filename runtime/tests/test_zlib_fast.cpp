// SPDX-License-Identifier: GPL-3.0-or-later
// Tests for src/core/zlib_fast.cpp: a stream of deflate's fixed codes is written here, run through inflate_fast piece by piece as zlib's
// inflate would, and compared with the bytes it stands for. The games' own copies were compared with it outside the repository.
#include "test_framework.h"

#include "nxrt/zlib_fast.h"

#include <cstdint>
#include <cstring>
#include <random>
#include <vector>

NXTEST_GROUP(zlib_fast)

namespace {

struct Code { uint8_t op, bits; uint16_t val; };
constexpr nxrt::zlib_fast::Site kSite{1, 0x111, 0x222, 0x333};
constexpr uint32_t kModeLen = 16200, kModeType = 16191, kModeBad = 16209;

unsigned reversed(unsigned v, unsigned n) {
    unsigned r = 0;
    for (; n; --n, v >>= 1) r = r << 1 | (v & 1);
    return r;
}

struct Base { unsigned base, extra; };
Base length_code(unsigned i) { return i < 8 ? Base{3 + i, 0} : i == 28 ? Base{258, 0} : Base{3 + ((4 + i % 4) << (i / 4 - 1)), i / 4 - 1}; }
Base dist_code(unsigned i) { return i < 4 ? Base{1 + i, 0} : Base{1 + ((2 + i % 2) << (i / 2 - 1)), i / 2 - 1}; }
struct Huff { unsigned code, bits; };
Huff symbol(unsigned s) { return s < 144 ? Huff{0x30 + s, 8} : s < 256 ? Huff{0x190 + s - 144, 9} : s < 280 ? Huff{s - 256, 7} : Huff{0xc0 + s - 280, 8}; }

struct Guest {                          // z_stream, then the fields of inflate_state
    alignas(8) uint8_t strm[0x70] = {};
    alignas(8) uint8_t state[0x1bf0] = {};
    Code lens[512], dists[32];
    std::vector<uint8_t> window = std::vector<uint8_t>(32768);
    template <class T> T& at(uint8_t* p, size_t o) { return *reinterpret_cast<T*>(p + o); }
    template <class T> T& s(size_t o) { return at<T>(strm, o); }
    template <class T> T& st(size_t o) { return at<T>(state, o); }
    Guest() {
        for (unsigned i = 0; i < 288; ++i) {
            const Huff h = symbol(i);
            Code c{96, static_cast<uint8_t>(h.bits), 0};
            if (i < 256) c = {0, static_cast<uint8_t>(h.bits), static_cast<uint16_t>(i)};
            else if (i > 256 && i < 286) c = {static_cast<uint8_t>(16 + length_code(i - 257).extra), static_cast<uint8_t>(h.bits), static_cast<uint16_t>(length_code(i - 257).base)};
            else if (i >= 286) c.op = 64;
            for (unsigned k = reversed(h.code, h.bits); k < 512; k += 1u << h.bits) lens[k] = c;
        }
        for (unsigned i = 0; i < 32; ++i)
            dists[reversed(i, 5)] = i < 30 ? Code{static_cast<uint8_t>(16 + dist_code(i).extra), 5, static_cast<uint16_t>(dist_code(i).base)} : Code{64, 5, 0};
        s<uint64_t>(0x38) = reinterpret_cast<uint64_t>(state);
        st<uint32_t>(8) = kModeLen;
        st<uint32_t>(0x3c) = 32768;
        st<uint64_t>(0x48) = reinterpret_cast<uint64_t>(window.data());
        st<uint64_t>(0x68) = reinterpret_cast<uint64_t>(lens);
        st<uint64_t>(0x70) = reinterpret_cast<uint64_t>(dists);
        st<uint32_t>(0x78) = 9;
        st<uint32_t>(0x7c) = 5;
        st<uint32_t>(0x1be8) = 1;
    }
    void keep(const uint8_t* p, size_t n) {             // inflate's window after a call
        uint32_t &have = st<uint32_t>(0x40), &next = st<uint32_t>(0x44);
        for (; n; --n) {
            window[next] = *p++;
            next = (next + 1) & 32767;
            if (have < 32768) ++have;
        }
    }
};

struct Writer {
    std::vector<uint8_t> bytes, plain;
    uint64_t hold = 0;
    unsigned bits = 0;
    void put(unsigned v, unsigned n) {
        for (hold |= static_cast<uint64_t>(v) << bits, bits += n; bits >= 8; hold >>= 8, bits -= 8) bytes.push_back(static_cast<uint8_t>(hold));
    }
    void sym(unsigned s) { put(reversed(symbol(s).code, symbol(s).bits), symbol(s).bits); }
    void literal(uint8_t b) { sym(b); plain.push_back(b); }
    void match(unsigned len, unsigned dist) {
        unsigned i = 28, d = 29;
        while (length_code(i).base > len) --i;
        while (dist_code(d).base > dist) --d;
        sym(257 + i);
        put(len - length_code(i).base, length_code(i).extra);
        put(reversed(d, 5), 5);
        put(dist - dist_code(d).base, dist_code(d).extra);
        for (; len; --len) plain.push_back(plain[plain.size() - dist]);
    }
};

}  // namespace

NXTEST(literals_and_matches_across_output_pieces) {
    std::mt19937 rng(7);
    Writer w;
    for (int i = 0; i < 60000; ++i) {
        if (w.plain.empty() || rng() % 3 == 0) {
            w.literal(static_cast<uint8_t>(rng()));
        } else {
            const unsigned far = static_cast<unsigned>(std::min<size_t>(w.plain.size(), 32768));
            w.match(3 + rng() % (rng() % 4 ? 20 : 256), 1 + rng() % (rng() % 3 ? std::min(far, 40u) : far));
        }
    }
    w.sym(256);
    for (int i = 0; i < 16; ++i) w.put(0, 8);
    Guest g;
    std::vector<uint8_t> out(w.plain.size() + 1024, 0xEE);
    size_t in = 0, done = 0;
    int calls = 0;
    while (g.st<uint32_t>(8) == kModeLen && calls < 100000) {
        const uint32_t room = 258 + rng() % (rng() % 4 ? 50000 : 600), given = static_cast<uint32_t>(std::min<size_t>(w.bytes.size() - in, 6 + rng() % 9000));
        const size_t space = std::min<size_t>(room, out.size() - done);
        if (space < 258 || given < 6) break;
        g.s<uint64_t>(0) = reinterpret_cast<uint64_t>(w.bytes.data() + in);
        g.s<uint32_t>(8) = given;
        g.s<uint64_t>(0x18) = reinterpret_cast<uint64_t>(out.data() + done);
        g.s<uint32_t>(0x20) = static_cast<uint32_t>(space);
        nxrt::zlib_fast::inflate_fast(reinterpret_cast<uint64_t>(g.strm), static_cast<uint32_t>(space), kSite);
        const size_t made = space - g.s<uint32_t>(0x20);
        in += given - g.s<uint32_t>(8);
        g.keep(out.data() + done, made);
        done += made;
        ++calls;
        if (g.st<uint32_t>(0x58) >= 8) break;
    }
    CHECK(calls > 20);
    CHECK_EQ(g.st<uint32_t>(8), kModeType);
    CHECK_EQ(done, w.plain.size());
    CHECK(std::memcmp(out.data(), w.plain.data(), w.plain.size()) == 0);
    CHECK_EQ(out[w.plain.size()], 0xEE);                // nothing past the end is touched
}

NXTEST(errors_name_the_games_texts) {
    const auto run = [](const std::vector<uint8_t>& bytes) {
        Guest g;
        std::vector<uint8_t> out(1024);
        g.s<uint64_t>(0) = reinterpret_cast<uint64_t>(bytes.data());
        g.s<uint32_t>(8) = static_cast<uint32_t>(bytes.size());
        g.s<uint64_t>(0x18) = reinterpret_cast<uint64_t>(out.data());
        g.s<uint32_t>(0x20) = 1024;
        nxrt::zlib_fast::inflate_fast(reinterpret_cast<uint64_t>(g.strm), 1024, kSite);
        return g.st<uint32_t>(8) == kModeBad ? g.s<uint64_t>(0x30) : 0;
    };
    Writer far, dist, len;
    far.literal(1), far.sym(257), far.put(reversed(4, 5), 5), far.put(0, 1);
    dist.literal(1), dist.sym(257), dist.put(reversed(30, 5), 5);
    len.literal(1), len.sym(286);
    for (Writer* w : {&far, &dist, &len}) for (int i = 0; i < 16; ++i) w->put(0, 8);
    CHECK_EQ(run(far.bytes), kSite.too_far);
    CHECK_EQ(run(dist.bytes), kSite.bad_dist);
    CHECK_EQ(run(len.bytes), kSite.bad_litlen);
}
