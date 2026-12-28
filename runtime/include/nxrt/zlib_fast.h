// SPDX-License-Identifier: GPL-3.0-or-later
// zlib's inflate_fast on the host. The games link zlib (1.2.11 or 1.3.1, the same structures) and unpack much of what they load with it.
// Translated, that loop takes several times as long as compiled code. A game names its copy of the function and its three error texts,
// and an entry hook runs this one on the game's own z_stream and inflate_state. inflate itself stays the game's.
//
// [boot] native_inflate = false leaves the game's function in place.
#pragma once
#include <cstdint>

#include "nxrt/abi.h"

namespace nxrt::zlib_fast {

struct Site {
    uint64_t inflate_fast = 0;      // guest address; the module's site list needs an `entryhook` there
    uint64_t bad_litlen = 0;        // "invalid literal/length code"
    uint64_t bad_dist = 0;          // "invalid distance code"
    uint64_t too_far = 0;           // "invalid distance too far back"
};

// zlib's contract: at least 6 bytes of input and 258 of room for output, `start` = avail_out when inflate was called.
void inflate_fast(uint64_t strm, uint32_t start, const Site& site);

void install(const Site& site);

}  // namespace nxrt::zlib_fast
