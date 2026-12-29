// SPDX-License-Identifier: GPL-3.0-or-later
// The engine's memory regions take a mutex only when their maker asks for it, and the ones that the file threads load clouds and layers into
// do not. On the console those four threads share a core at one priority, so none interrupts another; here they run at the same time and
// damage the region: a crash in the first seconds of some starts, or later when what they loaded is drawn.
//
// The engine picks a region's flags in two places, 0x38 without and 0x3a with the mutex (`csel`). A port names the instruction after each
// `csel` and the register it writes, and lists the addresses in its sites file (inline). The mutex itself always exists, so every region uses it.
// Found by nxnative (seedds/nxnative 9215a6dd and 60730379, MIT): there 9 of 25 starts of Xenoblade 1 crashed, and none of 30 with the mutex.
#pragma once
#include <cstdint>

#include "nxrt/abi.h"
#include "nxrt/hooks.h"

namespace nxrt::monolith::regions {

struct Place {
    uint32_t after_csel = 0;
    uint32_t reg = 9;
};

inline void on_flags(::Ctx* c, uint64_t, void* reg) {
    uint64_t& flags = c->x[reinterpret_cast<uintptr_t>(reg)];
    if (flags == 0x38) flags = 0x3a;      // anything else is not the code this was made for
}

inline void install(uint64_t main_base, const Place (&places)[2]) {
    for (const Place& p : places) nxrt::hook_add_inline(main_base + p.after_csel, on_flags, reinterpret_cast<void*>(static_cast<uintptr_t>(p.reg)));
}

}  // namespace nxrt::monolith::regions
