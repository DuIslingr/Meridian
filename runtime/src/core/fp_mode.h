// SPDX-License-Identifier: GPL-3.0-or-later
// The floating-point mode of the host threads that run guest code. nx_set_fpcr (recomp ctx.h) puts the guest's flush-to-zero and rounding mode
// into MXCSR and nothing else in the lifted code looks at it, so a driver, an overlay or a codec that leaves another mode on such a thread
// changes the game's arithmetic from there on; a new Linux thread also starts with the mode of the thread that made it. fp_mode_sync compares
// MXCSR with the guest's own FPCR and puts it back, and gives this thread the guest's default-NaN mode, which a fiber brings along. It
// runs where a guest thread or fiber starts and around every SVC: a register read and two compares.
#pragma once
#include <cstdint>

#include "nxrt/abi.h"

#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace nxrt {

void fp_mode_note(uint32_t found, uint32_t wanted, const char* where);   // counts and logs a mode that was put back
uint64_t fp_mode_repairs();                                              // how often that happened (tests, the end-of-run log)

// MXCSR without its six status flags, for a guest FPCR (RMode in bits 22-23, FZ in bit 24); every exception masked.
constexpr uint32_t fp_mode_for(uint64_t fpcr) {
    constexpr uint32_t rc[4] = {0u, 2u, 1u, 3u};
    return 0x1F80u | rc[fpcr >> 22 & 3] << 13 | (fpcr & 0x01000000u ? 0x8040u : 0u);
}

// `inherited`: a thread or fiber that starts, whose mode comes from its maker; that is put right without a word.
inline void fp_mode_sync(const ::Ctx* c, const char* where, bool inherited = false) {
    if (nx_fp_dn != (c->fpcr >> 25 & 1)) [[unlikely]] fp_dn_put(c->fpcr);
#if defined(__x86_64__) || defined(_M_X64)
    const uint32_t now = _mm_getcsr(), want = fp_mode_for(c->fpcr);
    if ((now & 0xFFC0u) == want) [[likely]] return;
    _mm_setcsr((now & 0x3Fu) | want);
    if (!inherited) fp_mode_note(now & 0xFFC0u, want, where);
#else
    (void)c, (void)where, (void)inherited;
#endif
}

}  // namespace nxrt
