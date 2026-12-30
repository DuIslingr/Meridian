// SPDX-License-Identifier: GPL-3.0-or-later
// LZ4: written from lz4_Block_format.md and lz4_Frame_format.md of github.com/lz4/lz4.
//
// ZBIC: zstd (RFC 8878) with another magic number and another way to write its probability tables. A frame is made into a zstd frame by writing
// these tables anew, and libzstd does the rest; recomp/nxrecomp/zbic.py is the same for the recompiler and explains the format. What the format is
// was learned from ScarletNX (GPL-3.0-or-later, src/common/utilities/zbic.c, commit e1ceb819b) and Atmosphere (GPL-2.0: facts only).
#include "unpack.h"

#include <zstd.h>

#include <bit>
#include <cstdlib>
#include <cstring>

namespace nxrt::unpack {
namespace {

uint32_t rd32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }

// One block into dst from `op` on; matches may reach back to dst's first byte. `op` moves behind it.
bool block_into(const uint8_t* src, size_t n, uint8_t* dst, size_t& op, size_t dst_size) {
    size_t ip = 0;
    auto more = [&](size_t& len) {                                // a length that does not fit into the token's four bits
        if (len != 15) return true;
        unsigned b;
        do {
            if (ip >= n) return false;
            len += b = src[ip++];
        } while (b == 255);
        return true;
    };
    while (ip < n) {
        const unsigned token = src[ip++];
        size_t lit = token >> 4;
        if (!more(lit) || lit > n - ip || lit > dst_size - op) return false;
        std::memcpy(dst + op, src + ip, lit);
        ip += lit;
        op += lit;
        if (ip >= n) break;                                       // the last sequence has literals only
        if (n - ip < 2) return false;
        const size_t off = src[ip] | static_cast<size_t>(src[ip + 1]) << 8;
        ip += 2;
        if (off == 0 || off > op) return false;
        size_t len = token & 15;
        if (!more(len)) return false;
        len += 4;
        if (len > dst_size - op) return false;
        for (size_t i = 0; i < len; i++) dst[op + i] = dst[op - off + i];   // overlapping copies are the point of LZ4
        op += len;
    }
    return true;
}

// ---- ZBIC ----

struct Bad {};                                                    // damaged data; caught in zbic()
void need(bool ok) { if (!ok) throw Bad{}; }

struct In {
    const uint8_t* p;
    size_t n;
    uint8_t operator[](size_t i) const { need(i < n); return p[i]; }
    In from(size_t at) const { need(at <= n); return {p + at, n - at}; }
    In first(size_t len) const { need(len <= n); return {p, len}; }
    uint64_t le(size_t bytes) const { uint64_t v = 0; for (size_t i = 0; i < bytes; i++) v |= uint64_t{(*this)[i]} << (8 * i); return v; }
};
using Out = std::vector<uint8_t>;
void add(Out& o, In d) { o.insert(o.end(), d.p, d.p + d.n); }
void add_le(Out& o, uint64_t v, size_t bytes) { for (size_t i = 0; i < bytes; i++) o.push_back(static_cast<uint8_t>(v >> (8 * i))); }

// Reads the table at the start of `d`, appends it to `out` as zstd has it, and returns how long it was.
size_t table(In d, Out& out) {
    const int low = d[0] >> 7;
    size_t left = d[0] & 0x7F;
    const size_t used = left + 1;
    need(used <= d.n);
    uint64_t value = 0;
    auto take = [&](uint64_t radix) {
        while (left && value < uint64_t{1} << 40) value = value << 8 | d[left--];
        const uint64_t digit = value % radix;
        value /= radix;
        return static_cast<int>(digit);
    };
    const int last = take(52) + 1, log = take(8) + 5;
    int sums[65] = {};
    const int end = 1 << std::bit_width(static_cast<unsigned>(last));
    sums[end] = take(uint64_t{1} << log) + (low ? last + 2 : 1);
    struct { int a, b; } todo[16];
    int waiting = 0;
    todo[waiting++] = {0, end};
    while (waiting) {
        const auto [a, b] = todo[--waiting];
        if (b - a < 2) continue;
        const int mid = (a + b) / 2;
        need(sums[a] <= sums[b]);
        sums[mid] = sums[a] + (sums[a] == sums[b] ? 0 : take(static_cast<uint64_t>(sums[b] - sums[a]) + 1));
        todo[waiting++] = {a, mid};
        todo[waiting++] = {mid, b};                               // the upper half first
    }
    if (sums[1]) take(static_cast<uint64_t>(sums[1]) + 1);        // stored for the interval [0, 1] and of no use
    need(!left);
    int counts[64], total = 0;
    for (int i = 0; i <= last; i++) {
        counts[i] = sums[i + 1] - sums[i] - low;
        need(counts[i] >= -1);
        total += std::abs(counts[i]);
    }
    need(total == 1 << log);

    // RFC 8878, 4.1.1
    uint64_t bits = static_cast<uint64_t>(log - 5);
    int have = 4;
    auto put = [&](int v, int width) {
        bits |= static_cast<uint64_t>(v) << have;
        for (have += width; have >= 8; have -= 8, bits >>= 8) out.push_back(static_cast<uint8_t>(bits));
    };
    int remaining = (1 << log) + 1;
    for (int i = 0; remaining > 1;) {
        const int c = counts[i++], v = c + 1;
        const int width = std::bit_width(static_cast<unsigned>(remaining)), half = 1 << (width - 1);
        const int few = 2 * half - 1 - remaining;                 // so many of the smallest values take a bit less
        if (v < few) put(v, width - 1);
        else put(v >= half ? v + few : v, width);
        remaining -= std::abs(c);
        if (c == 0) {                                             // how many more zeros follow, in threes
            int zeros = 0;
            for (; remaining > 1 && counts[i] == 0; i++) zeros++;
            for (; zeros >= 3; zeros -= 3) put(3, 2);
            put(zeros, 2);
        }
    }
    if (have) out.push_back(static_cast<uint8_t>(bits));
    return used;
}

// The literals section at the start of a compressed block. Returns its length in `b`.
size_t literals(In b, Out& out) {
    static constexpr struct { int head, width; } kForms[4] = {{3, 10}, {3, 10}, {4, 14}, {5, 18}};
    const int kind = b[0] & 3;
    int form = b[0] >> 2 & 3;
    if (kind < 2) {                                               // stored, or one byte that repeats
        const size_t head = form == 1 ? 2 : form == 3 ? 3 : 1;
        const size_t n = head + (kind == 0 ? static_cast<size_t>(b.le(head) >> (form & 1 ? 4 : 3)) : 1);
        add(out, b.first(n));
        return n;
    }
    auto [head, width] = kForms[form];
    const uint64_t v = b.le(static_cast<size_t>(head)) >> 4, size = v & ((uint64_t{1} << width) - 1);
    const size_t n = static_cast<size_t>(head) + static_cast<size_t>(v >> width);
    const In body = b.first(n).from(static_cast<size_t>(head));
    if (kind == 3 || body[0] >= 128) {                            // no Huffman table, or one that is stored plainly
        add(out, b.first(n));
        return n;
    }
    Out fresh{0};
    const In weights = body.from(1).first(body[0]);
    add(fresh, weights.from(table(weights, fresh)));
    need(fresh.size() <= 128);
    fresh[0] = static_cast<uint8_t>(fresh.size() - 1);
    add(fresh, body.from(1u + body[0]));
    while (fresh.size() >> width) {                               // the sizes need a longer field
        need(form == 1 || form == 2);
        head = kForms[++form].head;
        width = kForms[form].width;
    }
    add_le(out, static_cast<uint64_t>(kind | form << 2) | size << 4 | static_cast<uint64_t>(fresh.size()) << (4 + width), static_cast<size_t>(head));
    out.insert(out.end(), fresh.begin(), fresh.end());
    return n;
}

void block(In b, Out& out) {
    b = b.from(literals(b, out));
    const size_t head = b[0] < 128 ? 1 : b[0] < 255 ? 2 : 3;
    const bool sequences = b[0] != 0;
    add(out, b.first(head));
    b = b.from(head);
    if (sequences) {
        const int modes = b[0];
        out.push_back(b[0]);
        b = b.from(1);
        for (int shift = 6; shift; shift -= 2) {                  // literal lengths, offsets, match lengths
            const int mode = modes >> shift & 3;
            if (mode == 1) {                                      // one symbol
                out.push_back(b[0]);
                b = b.from(1);
            } else if (mode == 2) {
                b = b.from(table(b, out));
            }
        }
    }
    add(out, b);
}

void to_zstd(In d, Out& out) {
    while (d.n) {
        need(is_zbic(d.p, d.n));
        const int flags = d[4], single = flags >> 5 & 1;
        const size_t kDict[4] = {0, 1, 2, 4}, kSize[4] = {static_cast<size_t>(single), 2, 4, 8};
        const size_t head = 5 + static_cast<size_t>(!single) + kDict[flags & 3] + kSize[flags >> 6];
        add_le(out, ZSTD_MAGICNUMBER, 4);
        add(out, d.first(head).from(4));
        d = d.from(head);
        for (bool last = false; !last;) {
            const uint64_t v = d.le(3);
            last = v & 1;
            const int kind = v >> 1 & 3;
            size_t size = static_cast<size_t>(v >> 3);
            const In body = d.from(3).first(kind == 1 ? 1 : size);
            const size_t at = out.size();
            add_le(out, v, 3);
            if (kind == 2) {
                block(body, out);
                size = out.size() - at - 3;
                need(size < 1u << 21);
                for (size_t i = 0; i < 3; i++) out[at + i] = static_cast<uint8_t>(((v & 7) | size << 3) >> (8 * i));
            } else {
                add(out, body);
            }
            d = d.from(3 + body.n);
        }
        const size_t sum = flags & 4 ? 4 : 0;                     // a checksum of the content
        add(out, d.first(sum));
        d = d.from(sum);
    }
}

// The checksum of LZ4's frames (XXH32, seed 0).
uint32_t xxh32(const uint8_t* p, size_t n) {
    constexpr uint32_t a = 2654435761u, b = 2246822519u, c = 3266489917u, d = 668265263u, e = 374761393u;
    const uint8_t* const end = p + n;
    uint32_t h = e;
    if (n >= 16) {
        uint32_t v[4] = {a + b, b, 0, 0u - a};
        for (; end - p >= 16; p += 16)
            for (size_t i = 0; i < 4; i++) v[i] = std::rotl(v[i] + rd32(p + 4 * i) * b, 13) * a;
        h = std::rotl(v[0], 1) + std::rotl(v[1], 7) + std::rotl(v[2], 12) + std::rotl(v[3], 18);
    }
    h += static_cast<uint32_t>(n);
    for (; end - p >= 4; p += 4) h = std::rotl(h + rd32(p) * c, 17) * d;
    for (; p < end; p++) h = std::rotl(h + *p * e, 11) * a;
    h = (h ^ h >> 15) * b;
    h = (h ^ h >> 13) * c;
    return h ^ h >> 16;
}

}  // namespace

bool lz4_block(const uint8_t* src, size_t n, uint8_t* dst, size_t dst_size) {
    size_t op = 0;
    return block_into(src, n, dst, op, dst_size) && op == dst_size;
}

bool lz4_frame(const uint8_t* src, size_t n, uint8_t* dst, size_t dst_size) {
    if (n < 7 || rd32(src) != 0x184D2204u || src[4] >> 6 != 1) return false;
    const unsigned flags = src[4];
    size_t ip = 7 + (flags & 8 ? 8 : 0) + (flags & 1 ? 4 : 0);    // the content's size and a dictionary's number; a check byte ends the header
    size_t op = 0;
    for (;;) {
        if (ip > n || n - ip < 4) return false;
        const uint32_t word = rd32(src + ip), size = word & 0x7FFFFFFFu;
        ip += 4;
        if (!word) {                                              // the end mark, and a checksum of the content
            if (flags & 4 && (n - ip < 4 || rd32(src + ip) != xxh32(dst, op))) return false;
            return op == dst_size;
        }
        if (size > n - ip) return false;
        if (word >> 31) {                                         // not compressed
            if (size > dst_size - op) return false;
            std::memcpy(dst + op, src + ip, size);
            op += size;
        } else if (!block_into(src + ip, size, dst, op, dst_size)) {
            return false;
        }
        if (flags & 16) {                                         // a checksum of the block as it is stored
            if (n - ip - size < 4 || rd32(src + ip + size) != xxh32(src + ip, size)) return false;
            ip += 4;
        }
        ip += size;
    }
}

bool is_zbic(const uint8_t* src, size_t n) { return n >= 4 && std::memcmp(src, "ZBIC", 4) == 0; }

bool zbic(const uint8_t* src, size_t n, uint8_t* dst, size_t dst_size) {
    Out z;
    z.reserve(n + n / 64 + 64);
    try {
        to_zstd({src, n}, z);
    } catch (const Bad&) {
        return false;
    }
    return ZSTD_decompress(dst, dst_size, z.data(), z.size()) == dst_size;
}

}  // namespace nxrt::unpack
