// SPDX-License-Identifier: GPL-3.0-or-later
// The texture streamer's limits. A model is shown with small textures first; the full-size ones follow, as many per frame as a console can
// move: by the bytes begun in this round, and by the number of file reads at a time. [<game>] texture_stream_mb is the first limit here (16;
// 0 leaves both as they are), and reads may use all places of the list.
//   budget   entry of "may another one begin": x0 = the streamer, +0x3e8 the bytes so far, +0x3e4 the game's limit; the answer is w0
//   room     entry of "is there room for another read": bit 0 of w1 allows all places
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>

#include "nxrt/abi.h"
#include "nxrt/config.h"
#include "nxrt/hooks.h"

namespace nxrt::monolith::textures {

struct Places { uint32_t budget = 0, room = 0; };
inline uint32_t g_limit = 0;

inline int on_budget(::Ctx* c, uint64_t, void*) {
    uint32_t v[2];      // the game's limit, the bytes so far
    std::memcpy(v, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(c->x[0])) + 0x3e4, sizeof v);
    c->x[0] = v[1] <= std::max(v[0], g_limit);
    return 1;
}
inline int on_room(::Ctx* c, uint64_t, void*) {
    c->x[1] |= 1;
    return 0;
}

inline void install(uint64_t main_base, const char* section, const Places& p) {
    const int64_t mb = nxrt::config_get_int(section, "texture_stream_mb", 16);
    if (mb <= 0) return;
    g_limit = static_cast<uint32_t>(std::min<int64_t>(mb, 256)) << 20;
    if (p.budget) nxrt::hook_add_entry(main_base + p.budget, on_budget);
    if (p.room) nxrt::hook_add_entry(main_base + p.room, on_room);
}

}  // namespace nxrt::monolith::textures
