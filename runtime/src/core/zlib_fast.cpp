// SPDX-License-Identifier: GPL-3.0-or-later
// After inffast.c of zlib 1.3.1, ALTERED from the original: guest structure layouts, a 64-bit refill, block copies.
//   Copyright (C) 1995-2017 Mark Adler
//   This software is provided 'as-is', without any express or implied warranty. In no event will the authors be held liable for any
//   damages arising from the use of this software. Permission is granted to anyone to use this software for any purpose, including
//   commercial applications, and to alter it and redistribute it freely, subject to the following restrictions:
//   1. The origin of this software must not be misrepresented; you must not claim that you wrote the original software. If you use this
//      software in a product, an acknowledgment in the product documentation would be appreciated but is not required.
//   2. Altered source versions must be plainly marked as such, and must not be misrepresented as being the original software.
//   3. This notice may not be removed or altered from any source distribution.
//   Jean-loup Gailly, Mark Adler
// The idea of running it on the guest's structures: ov_inflate.c of AksharDP/xc2-recomp (MIT).
#include "nxrt/zlib_fast.h"

#include <cstddef>
#include <cstring>

#include "nxrt/config.h"
#include "nxrt/hooks.h"
#include "nxrt/log.h"

namespace nxrt::zlib_fast {
namespace {

struct Stream {                 // z_stream with 64-bit longs
    uint64_t next_in;
    uint32_t avail_in, pad0;
    uint64_t total_in;
    uint64_t next_out;
    uint32_t avail_out, pad1;
    uint64_t total_out, msg, state;
};
static_assert(offsetof(Stream, next_out) == 0x18 && offsetof(Stream, msg) == 0x30 && offsetof(Stream, state) == 0x38);

struct Code { uint8_t op, bits; uint16_t val; };

struct State {                  // inflate_state of 1.2.11 to 1.3.1, up to the fields used here
    uint64_t strm;
    uint32_t mode, last, wrap, havedict, flags, dmax;
    uint64_t check, total, head;
    uint32_t wbits, wsize, whave, wnext;
    uint64_t window, hold;
    uint32_t bits, length, offset, extra;
    uint64_t lencode, distcode;
    uint32_t lenbits, distbits;
};
static_assert(offsetof(State, mode) == 8 && offsetof(State, wsize) == 0x3c && offsetof(State, window) == 0x48 && offsetof(State, bits) == 0x58 &&
              offsetof(State, lencode) == 0x68 && offsetof(State, distbits) == 0x7c);
constexpr size_t kSane = 0x1be8;                        // State::sane, after the work areas
constexpr uint32_t kModeType = 16191, kModeBad = 16209;
constexpr unsigned kSymbol = 48;                        // most bits of one length and distance: 15 + 5 + 15 + 13
constexpr ptrdiff_t kLongest = 258;                     // most bytes of one symbol

template <class T>
const T* guest(uint64_t a) { return reinterpret_cast<const T*>(a); }

// Copies a match out of what was written before: exactly `len` bytes, the two may overlap.
inline uint8_t* copy_match(uint8_t* out, unsigned dist, unsigned len) {
    const uint8_t* from = out - dist;
    if (dist >= 16)
        for (; len >= 16; len -= 16, out += 16, from += 16) std::memcpy(out, from, 16);
    if (dist >= 8)
        for (; len >= 8; len -= 8, out += 8, from += 8) std::memcpy(out, from, 8);
    else if (dist == 1) {
        std::memset(out, *from, len);
        return out + len;
    }
    while (len--) *out++ = *from++;
    return out;
}

}  // namespace

void inflate_fast(uint64_t strm_address, uint32_t start, const Site& site) {
    Stream& strm = *reinterpret_cast<Stream*>(strm_address);
    State& st = *reinterpret_cast<State*>(strm.state);
    const uint8_t* in = guest<uint8_t>(strm.next_in);
    const uint8_t* const in_end = in + strm.avail_in;
    uint8_t* out = reinterpret_cast<uint8_t*>(strm.next_out);
    uint8_t* const beg = out - (start - strm.avail_out);
    uint8_t* const out_end = out + strm.avail_out;
    const uint8_t* const window = guest<uint8_t>(st.window);
    const unsigned wsize = st.wsize, whave = st.whave, wnext = st.wnext;
    const Code* const lcode = guest<Code>(st.lencode);
    const Code* const dcode = guest<Code>(st.distcode);
    const uint64_t lmask = (1ull << st.lenbits) - 1, dmask = (1ull << st.distbits) - 1;
    uint64_t hold = st.hold;                            // may hold input beyond `bits`; the same input is then added again
    unsigned bits = st.bits;

    do {
        if (bits < kSymbol) {
            if (in_end - in >= 8) {
                uint64_t next;
                std::memcpy(&next, in, 8);
                hold |= next << bits;
                in += (63 - bits) >> 3;
                bits |= 56;
            } else {
                for (; bits < kSymbol && in < in_end; bits += 8) hold |= static_cast<uint64_t>(*in++) << bits;
            }
        }
        const auto drop = [&](unsigned n) { hold >>= n; bits -= n; };
        const auto low = [&](unsigned n) { return static_cast<unsigned>(hold & ((1u << n) - 1)); };

        Code here = lcode[hold & lmask];
        while (here.op && !(here.op & 0x70)) {          // a second table
            drop(here.bits);
            here = lcode[here.val + low(here.op)];
        }
        drop(here.bits);
        if (here.op == 0) {
            *out++ = static_cast<uint8_t>(here.val);
            continue;
        }
        if (!(here.op & 16)) {
            if (here.op & 32) {
                st.mode = kModeType;                    // end of the block
            } else {
                strm.msg = site.bad_litlen;
                st.mode = kModeBad;
            }
            break;
        }
        unsigned len = here.val + low(here.op & 15);
        drop(here.op & 15);

        here = dcode[hold & dmask];
        while (!(here.op & 0x50)) {
            drop(here.bits);
            here = dcode[here.val + low(here.op)];
        }
        drop(here.bits);
        if (!(here.op & 16)) {
            strm.msg = site.bad_dist;
            st.mode = kModeBad;
            break;
        }
        const unsigned dist = here.val + low(here.op & 15);
        drop(here.op & 15);

        const auto written = static_cast<unsigned>(out - beg);
        if (dist > written) {                           // starts in the window, a ring of `wsize` whose next byte goes to `wnext`
            unsigned back = dist - written;
            if (back > whave && *guest<uint32_t>(strm.state + kSane)) {
                strm.msg = site.too_far;
                st.mode = kModeBad;
                break;
            }
            const auto from_window = [&](const uint8_t* from, unsigned n) {
                if (n > len) n = len;
                std::memcpy(out, from, n);
                out += n;
                len -= n;
            };
            if (wnext == 0) {
                from_window(window + (wsize - back), back);
            } else if (back > wnext) {
                back -= wnext;
                from_window(window + (wsize - back), back);
                from_window(window, wnext);
            } else {
                from_window(window + (wnext - back), back);
            }
        }
        if (len) out = copy_match(out, dist, len);
    } while (bits + 8 * (in_end - in) >= static_cast<ptrdiff_t>(kSymbol) && out_end - out >= kLongest);

    in -= bits >> 3;                                    // whole bytes not used go back
    bits &= 7;
    strm.next_in = reinterpret_cast<uint64_t>(in);
    strm.next_out = reinterpret_cast<uint64_t>(out);
    strm.avail_in = static_cast<uint32_t>(in_end - in);
    strm.avail_out = static_cast<uint32_t>(out_end - out);
    st.hold = hold & ((1u << bits) - 1);
    st.bits = bits;
}

void install(const Site& site) {
    if (!site.inflate_fast) return;
    if (!config_get_bool("boot", "native_inflate", true)) {
        NXLOG_I("zlib", "unpacking stays with the game's own code ([boot] native_inflate = false)");
        return;
    }
    static Site s;
    s = site;
    hook_add_entry(site.inflate_fast, [](::Ctx* c, uint64_t, void*) -> int {
        inflate_fast(c->x[0], static_cast<uint32_t>(c->x[1]), s);
        return 1;
    });
}

}  // namespace nxrt::zlib_fast
