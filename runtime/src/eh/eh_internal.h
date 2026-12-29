// SPDX-License-Identifier: GPL-3.0-or-later
// Internal to src/eh: the per-thread stack of catch frames shared by the unwinder (landing) and nx_catch_call (establishing).
#pragma once
#include <setjmp.h>

#include <cstdint>
#include <vector>

#include "nxrt/abi.h"

namespace nxrt::eh::detail {

// One nx_catch_call activation. The unwinder finds the one whose cfa equals the CFA of the frame it lands in, stores the landing pad
// and longjmps to jb; nx_catch_call then calls body(c, pad).
struct CatchRec {
    jmp_buf jb;
    void (*body)(Ctx*, uint64_t) = nullptr;
    uint64_t cfa = 0;              // guest SP at entry of the function = its CFA
    volatile uint64_t pad = 0;
    volatile bool landed = false;  // set by the unwinder right before the longjmp
};

// thread_local; the top is the innermost activation. A fiber takes its own along (core/fiber_hle.cpp), perhaps to another thread, so the
// address must be looked up at every call.
#if defined(__clang__) || defined(__GNUC__)
__attribute__((noinline))
#else
__declspec(noinline)
#endif
std::vector<CatchRec*>& catch_stack();

}  // namespace nxrt::eh::detail
