// SPDX-License-Identifier: GPL-3.0-or-later
// The Switch 2 processor's additions (nxrecomp/cxx_a78.h): each instruction lifted on its own by lift_cases.py, against results worked out by hand
// from the Arm manual (and a few older instructions the tables of a64_cases.cpp do not have), and the half-precision arithmetic against exact rational arithmetic (half_values.py).
#include "nxrecomp/cxx.h"
#include <cstdio>
#include <cstring>

using Step = void (*)(Ctx*);
static uint64_t g_next;
static int g_checks, g_failures;
extern "C" uint64_t nx_ex_gen[NX_EX_SLOTS];
extern "C" void guest_unimpl(uint64_t, uint32_t insn, const char*) { ++g_failures; printf("FAIL %08x is not translated\n", insn); }
#include "a78_steps.inc"

struct Row {
    uint32_t word;
    const char* text;
    uint64_t v0[2], v1[2], v2[2], want[2];               // low half first; the result is in v0, or in x0 (the forms with W or X for a result)
    uint32_t fpcr = 0;
    int flags = -1;                                      // what FPSR shows afterwards; -1: not looked at
};
constexpr uint32_t kUp = 1u << 22, kDown = 2u << 22, kFz = 1u << 24;       // FPCR: round up, round down; flush to zero
constexpr uint32_t kDn = 1u << 25, kAhp = 1u << 26;                       // default NaNs; alternative half precision
constexpr int kQc = 1 << 27;                                              // FPSR: an element was saturated
#ifdef NX_X86_VEC
constexpr uint64_t kUlp = 1;
#else
constexpr uint64_t kUlp = 0;                             // without MXCSR, rounding to half precision is to nearest
#endif
#ifdef NX_X86_VEC
#define NX_HAS_FLAGS 1
#else
#define NX_HAS_FLAGS 0
#endif
static const Row kRows[] = {
    {0x4e829420, "sdot v0.4s, v1.16b, v2.16b", {0x0ull, 0x0ull}, {0x0807060504030201ull, 0x100f0e0d0c0b0a09ull}, {0xffffffffffffffffull, 0xffffffffffffffffull}, {0xffffffe6fffffff6ull, 0xffffffc6ffffffd6ull}},
    {0x6e829420, "udot v0.4s, v1.16b, v2.16b", {0x0ull, 0x0ull}, {0x0807060504030201ull, 0x100f0e0d0c0b0a09ull}, {0xffffffffffffffffull, 0xffffffffffffffffull}, {0x000019e6000009f6ull, 0x000039c6000029d6ull}},
    {0x4e829c20, "usdot v0.4s, v1.16b, v2.16b", {0x0ull, 0x0ull}, {0x0807060504030201ull, 0xffffffffffffffffull}, {0xffffffffffffffffull, 0xffffffffffffffffull}, {0xffffffe6fffffff6ull, 0xfffffc04fffffc04ull}},
    {0x4f22f020, "sudot v0.4s, v1.16b, v2.4b[1]", {0x0ull, 0x0ull}, {0x0807060504030201ull, 0xffffffffffffffffull}, {0xffffffff00000000ull, 0x0ull}, {0x000019e6000009f6ull, 0xfffffc04fffffc04ull}},
    {0x0fa2e820, "sdot v0.2s, v1.8b, v2.4b[3]", {0x0000000100000001ull, 0x1ull}, {0x0807060504030201ull, 0x0ull}, {0x0ull, 0x0201010100000000ull}, {0x000000230000000full, 0x0ull}},
    {0x2e428420, "sqrdmlah v0.4h, v1.4h, v2.4h", {0x7fff000180000000ull, 0x0ull}, {0x7fff400080008000ull, 0x0ull}, {0x7fff000180007fffull, 0x0ull}, {0x7fff000200008001ull, 0x0ull}},
    {0x6fa2f020, "sqrdmlsh v0.4s, v1.4s, v2.s[1]", {0x0000000180000000ull, 0x0000000000000000ull}, {0x4000000080000000ull, 0x4000000040000000ull}, {0x4000000000000000ull, 0x0ull}, {0xe0000001c0000000ull, 0xe0000000e0000000ull}},
    {0x4e421420, "fadd v0.8h, v1.8h, v2.8h", {0x0ull, 0x0ull}, {0x7e017d01fc007bffull, 0x3c003c003c003c00ull}, {0x3c003c007c004000ull, 0x3c00bc0040003800ull}, {0x7e017f017e007bffull, 0x4000000042003e00ull}},
    {0x0e420420, "fmaxnm v0.4h, v1.4h, v2.4h", {0xffffffffffffffffull, 0xffffffffffffffffull}, {0x7e0080003c00c000ull, 0x0ull}, {0x3c0000007d014000ull, 0x0ull}, {0x3c0000007f014000ull, 0x0ull}},
    {0x0e423420, "fmax v0.4h, v1.4h, v2.4h", {0x0ull, 0x0ull}, {0x7e0080003c00c000ull, 0x0ull}, {0x3c0000007d014000ull, 0x0ull}, {0x7e0000007f014000ull, 0x0ull}},
    {0x6e421420, "faddp v0.8h, v1.8h, v2.8h", {0x0ull, 0x0ull}, {0x3c003c003c003c00ull, 0x4400420040003c00ull}, {0x4000400038003800ull, 0xbc003c003c003c00ull}, {0x4700420040004000ull, 0x0000400044003c00ull}},
    {0x2e422420, "fcmge v0.4h, v1.4h, v2.4h", {0x0ull, 0x0ull}, {0x7e0080003c00c000ull, 0x0ull}, {0x7e0000003c014000ull, 0x0ull}, {0x0000ffff00000000ull, 0x0ull}},
    {0x2ec22c20, "facgt v0.4h, v1.4h, v2.4h", {0x0ull, 0x0ull}, {0xbc0080003c00c000ull, 0x0ull}, {0x380000003c013c00ull, 0x0ull}, {0xffff00000000ffffull, 0x0ull}},
    {0x0ef8e820, "fcmlt v0.4h, v1.4h, #0.0", {0x0ull, 0x0ull}, {0x7e008000bc008001ull, 0x0ull}, {0x0ull, 0x0ull}, {0x00000000ffffffffull, 0x0ull}},
    {0x0f121820, "fmla v0.4h, v1.4h, v2.h[5]", {0x3c003c003c003c00ull, 0x0ull}, {0x3c004000bc003800ull, 0x0ull}, {0x0ull, 0x0000000040000000ull}, {0x42004500bc004000ull, 0x0ull}},
    {0x0f225020, "fmls v0.4h, v1.4h, v2.h[2]", {0x3c003c003c003c00ull, 0x0ull}, {0x3c004000bc003800ull, 0x0ull}, {0x0000400000000000ull, 0x0ull}, {0xbc00c20042000000ull, 0x0ull}},
    {0x5f329020, "fmul h0, h1, v2.h[3]", {0xffffffffffffffffull, 0xffffffffffffffffull}, {0x4200ull, 0xffffull}, {0x4000000000000000ull, 0x0ull}, {0x4600ull, 0x0ull}},
    {0x0e421c20, "fmulx v0.4h, v1.4h, v2.4h", {0x0ull, 0x0ull}, {0x7c0080000000fc00ull, 0x0ull}, {0x00007c007c004000ull, 0x0ull}, {0x4000c0004000fc00ull, 0x0ull}},
    {0x0f03ff00, "fmov v0.4h, #1.5", {0xffffffffffffffffull, 0xffffffffffffffffull}, {0x0ull, 0x0ull}, {0x0ull, 0x0ull}, {0x3e003e003e003e00ull, 0x0ull}},
    {0x4f06fe00, "fmov v0.8h, #-0.25", {0x0ull, 0x0ull}, {0x0ull, 0x0ull}, {0x0ull, 0x0ull}, {0xb400b400b400b400ull, 0xb400b400b400b400ull}},
    {0x2e798820, "frinta v0.4h, v1.4h", {0x0ull, 0x0ull}, {0xb8004100be003800ull, 0x0ull}, {0x0ull, 0x0ull}, {0xbc004200c0003c00ull, 0x0ull}},
    {0x0e798820, "frintn v0.4h, v1.4h", {0x0ull, 0x0ull}, {0xb8004100be003800ull, 0x0ull}, {0x0ull, 0x0ull}, {0x80004000c0000000ull, 0x0ull}},
    {0x0ef9b820, "fcvtzs v0.4h, v1.4h", {0x0ull, 0x0ull}, {0xfc007e00c1007bffull, 0x0ull}, {0x0ull, 0x0ull}, {0x80000000fffe7fffull, 0x0ull}},
    {0x2f19fc20, "fcvtzu v0.4h, v1.4h, #7", {0x0ull, 0x0ull}, {0xbc0038003c007c00ull, 0x0ull}, {0x0ull, 0x0ull}, {0x000000400080ffffull, 0x0ull}},
    {0x0e79d820, "scvtf v0.4h, v1.4h", {0x0ull, 0x0ull}, {0xffff000180007fffull, 0x0ull}, {0x0ull, 0x0ull}, {0xbc003c00f8007800ull, 0x0ull}},
    {0x2f11e420, "ucvtf v0.4h, v1.4h, #15", {0x0ull, 0x0ull}, {0xffff000180004000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x400002003c003800ull, 0x0ull}},
    {0x4e30f820, "fmaxv h0, v1.8h", {0xffffffffffffffffull, 0xffffffffffffffffull}, {0xbc00fc0000008000ull, 0x3c00400042003800ull}, {0x0ull, 0x0ull}, {0x4200ull, 0x0ull}},
    {0x4eb0c820, "fminnmv h0, v1.8h", {0x0ull, 0x0ull}, {0xbc00fe0000008000ull, 0x3c00400042003800ull}, {0x0ull, 0x0ull}, {0xbc00ull, 0x0ull}},
    {0x5e30d820, "faddp h0, v1.2h", {0x0ull, 0x0ull}, {0xffffffff3c004000ull, 0xffffull}, {0x0ull, 0x0ull}, {0x4200ull, 0x0ull}},
    {0x0ef9d820, "frecpe v0.4h, v1.4h", {0x0ull, 0x0ull}, {0x00007c0040003c00ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7c00000037fc3bfcull, 0x0ull}},
    {0x2ef9d820, "frsqrte v0.4h, v1.4h", {0x0ull, 0x0ull}, {0x8000bc0044003c00ull, 0x0ull}, {0x0ull, 0x0ull}, {0xfc007e0037fc3bfcull, 0x0ull}},
    {0x5ef9f820, "frecpx h0, h1", {0x0ull, 0x0ull}, {0x3c00ull, 0x0ull}, {0x0ull, 0x0ull}, {0x4000ull, 0x0ull}},
    {0x2ef9f820, "fsqrt v0.4h, v1.4h", {0x0ull, 0x0ull}, {0x8000bc0044004000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x80007e0040003da8ull, 0x0ull}},
    {0x2ef8f820, "fneg v0.4h, v1.4h", {0x0ull, 0xffffffffffffffffull}, {0x7e0080003c00c000ull, 0x0ull}, {0x0ull, 0x0ull}, {0xfe000000bc004000ull, 0x0ull}},
    // half-precision scalars: the default NaN is positive, the first signalling NaN wins, a move changes nothing
    {0x1ee22820, "fadd h0, h1, h2", {0x1ull, 0x1ull}, {0xffff7c00ull, 0x1ull}, {0xfc00ull, 0x0ull}, {0x7e00ull, 0x0ull}},
    {0x1ee23820, "fsub h0, h1, h2", {0x0ull, 0x0ull}, {0x7e01ull, 0x0ull}, {0x7d02ull, 0x0ull}, {0x7f02ull, 0x0ull}},
    {0x1ee20820, "fmul h0, h1, h2", {0x0ull, 0x0ull}, {0x0000ull, 0x0ull}, {0x7c00ull, 0x0ull}, {0x7e00ull, 0x0ull}},
    {0x1ee21820, "fdiv h0, h1, h2", {0x0ull, 0x0ull}, {0x0000ull, 0x0ull}, {0x8000ull, 0x0ull}, {0x7e00ull, 0x0ull}},
    {0x1ee28820, "fnmul h0, h1, h2", {0x0ull, 0x0ull}, {0x4000ull, 0x0ull}, {0x4200ull, 0x0ull}, {0xc600ull, 0x0ull}},
    {0x7ec21420, "fabd h0, h1, h2", {0x0ull, 0x0ull}, {0x3c00ull, 0x0ull}, {0x4200ull, 0x0ull}, {0x4000ull, 0x0ull}},
    {0x1ee20c20, "fcsel h0, h1, h2, eq", {0x0ull, 0x0ull}, {0x3c00ull, 0x0ull}, {0xffff7d01ull, 0x1ull}, {0x7d01ull, 0x0ull}},
    {0x1ee60020, "fmov w0, h1", {0x0ull, 0x0ull}, {0xffffffffffff3c00ull, 0x0ull}, {0x0ull, 0x0ull}, {0x3c00ull, 0x0ull}},
    {0x9ee60020, "fmov x0, h1", {0x0ull, 0x0ull}, {0xffffffffffff3c00ull, 0x0ull}, {0x0ull, 0x0ull}, {0x3c00ull, 0x0ull}},
    {0x7e30d820, "faddp s0, v1.2s", {0x0ull, 0x1ull}, {0xff8000007f800000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7fc00000ull, 0x0ull}},
    {0x7e70d820, "faddp d0, v1.2d", {0x0ull, 0x1ull}, {0x3ff0000000000000ull, 0x4000000000000000ull}, {0x0ull, 0x0ull}, {0x4008000000000000ull, 0x0ull}},
    // another rounding mode: FRINTX, FRINTI and the arithmetic follow it, FRINTN and FCVTNS do not
    {0x1ee74020, "frintx h0, h1", {0x0ull, 0x0ull}, {0x3d00ull, 0x0ull}, {0x0ull, 0x0ull}, {0x4000ull, 0x0ull}, kUp},
    {0x1ee7c020, "frinti h0, h1", {0x0ull, 0x0ull}, {0x3d00ull, 0x0ull}, {0x0ull, 0x0ull}, {0x4000ull, 0x0ull}, kUp},
    {0x1ee44020, "frintn h0, h1", {0x0ull, 0x0ull}, {0x3d00ull, 0x0ull}, {0x0ull, 0x0ull}, {0x3c00ull, 0x0ull}, kUp},
    {0x1e200020, "fcvtns w0, s1", {0x0ull, 0x0ull}, {0x3fa00000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x1ull, 0x0ull}, kUp},
    {0x9e610020, "fcvtnu x0, d1", {0x0ull, 0x0ull}, {0x3ff4000000000000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x1ull, 0x0ull}, kUp},
    {0x1ee22820, "fadd h0, h1, h2", {0x0ull, 0x0ull}, {0x3c00ull, 0x0ull}, {0x1000ull, 0x0ull}, {0x3c00ull + kUlp, 0x0ull}, kUp},
    {0x0e421420, "fadd v0.4h, v1.4h, v2.4h", {0x0ull, 0x0ull}, {0x3c00ull, 0x0ull}, {0x1000ull, 0x0ull}, {0x3c00ull + kUlp, 0x0ull}, kUp},
    {0x1e23c020, "fcvt h0, s1", {0x0ull, 0x0ull}, {0x3f801000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x3c00ull + kUlp, 0x0ull}, kUp},
    // ties away from zero in every rounding mode
    {0x1e264020, "frinta s0, s1", {0x0ull, 0x0ull}, {0x3f000000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x3f800000ull, 0x0ull}, kDown},
    {0x1e264020, "frinta s0, s1", {0x0ull, 0x0ull}, {0xc0200000ull, 0x0ull}, {0x0ull, 0x0ull}, {0xc0400000ull, 0x0ull}, kUp},
    {0x1e264020, "frinta s0, s1", {0x0ull, 0x0ull}, {0x4b000000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x4b000000ull, 0x0ull}, kUp},
    {0x1e264020, "frinta s0, s1", {0x0ull, 0x0ull}, {0x3effffffull, 0x0ull}, {0x0ull, 0x0ull}, {0x0ull, 0x0ull}, kUp},
    {0x1e264020, "frinta s0, s1", {0x0ull, 0x0ull}, {0xbe800000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x80000000ull, 0x0ull}},
    {0x1e664020, "frinta d0, d1", {0x0ull, 0x0ull}, {0x4004000000000000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x4008000000000000ull, 0x0ull}, kDown},
    {0x6e218820, "frinta v0.4s, v1.4s", {0x0ull, 0x0ull}, {0xbf0000003f000000ull, 0x4020000040200000ull}, {0x0ull, 0x0ull}, {0xbf8000003f800000ull, 0x4040000040400000ull}, kDown},
    {0x2e798820, "frinta v0.4h, v1.4h", {0x0ull, 0x0ull}, {0xb8004100be003800ull, 0x0ull}, {0x0ull, 0x0ull}, {0xbc004200c0003c00ull, 0x0ull}, kDown},
    {0x1e240020, "fcvtas w0, s1", {0x0ull, 0x0ull}, {0x40200000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x3ull, 0x0ull}, kDown},
    {0x9e650020, "fcvtau x0, d1", {0x0ull, 0x0ull}, {0x4004000000000000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x3ull, 0x0ull}, kDown},
    // an integer to a half is rounded once: 2049.0000153 is 2050, and 2^53 + 2^42 + 1 over 2^42 the same
    {0x1ec2c020, "scvtf h0, w1, #16", {0x0ull, 0x0ull}, {0x08010001ull, 0x0ull}, {0x0ull, 0x0ull}, {0x6801ull, 0x0ull}},
    {0x1ec2c020, "scvtf h0, w1, #16", {0x0ull, 0x0ull}, {0xf7feffffull, 0x0ull}, {0x0ull, 0x0ull}, {0xe801ull, 0x0ull}},
    {0x9ec25820, "scvtf h0, x1, #42", {0x0ull, 0x0ull}, {0x0020040000000001ull, 0x0ull}, {0x0ull, 0x0ull}, {0x6801ull, 0x0ull}},
    {0x9ee30020, "ucvtf h0, x1", {0x0ull, 0x0ull}, {2049ull, 0x0ull}, {0x0ull, 0x0ull}, {0x6800ull, 0x0ull}},
    {0x9ee30020, "ucvtf h0, x1", {0x0ull, 0x0ull}, {2049ull, 0x0ull}, {0x0ull, 0x0ull}, {0x6800ull + kUlp, 0x0ull}, kUp},
    {0x9ee30020, "ucvtf h0, x1", {0x0ull, 0x0ull}, {2051ull, 0x0ull}, {0x0ull, 0x0ull}, {0x6802ull - kUlp, 0x0ull}, kDown},
    {0x9ee30020, "ucvtf h0, x1", {0x0ull, 0x0ull}, {70000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7c00ull - kUlp, 0x0ull}, kDown},
    {0x9ee30020, "ucvtf h0, x1", {0x0ull, 0x0ull}, {70000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7c00ull, 0x0ull}, kUp},
    // the marks in FPSR: only FRINTX says "inexact" (0x10), and FRINTA leaves infinity alone
    {0x1ee74020, "frintx h0, h1", {0x0ull, 0x0ull}, {0x3e00ull, 0x0ull}, {0x0ull, 0x0ull}, {0x4000ull, 0x0ull}, 0, 0x10},
    {0x1ee7c020, "frinti h0, h1", {0x0ull, 0x0ull}, {0x3e00ull, 0x0ull}, {0x0ull, 0x0ull}, {0x4000ull, 0x0ull}, 0, 0},
    {0x2e799820, "frintx v0.4h, v1.4h", {0x0ull, 0x0ull}, {0x3e00ull, 0x0ull}, {0x0ull, 0x0ull}, {0x4000ull, 0x0ull}, 0, 0x10},
    {0x2ef99820, "frinti v0.4h, v1.4h", {0x0ull, 0x0ull}, {0x3e00ull, 0x0ull}, {0x0ull, 0x0ull}, {0x4000ull, 0x0ull}, 0, 0},
    {0x1e264020, "frinta s0, s1", {0x0ull, 0x0ull}, {0x7f800000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7f800000ull, 0x0ull}, 0, 0},
    {0x1e664020, "frinta d0, d1", {0x0ull, 0x0ull}, {0xfff0000000000000ull, 0x0ull}, {0x0ull, 0x0ull}, {0xfff0000000000000ull, 0x0ull}, 0, 0},
    // a NaN stays one: a signalling one becomes quiet and is an invalid operation (1)
    {0x1e264020, "frinta s0, s1", {0x0ull, 0x0ull}, {0x7fa00001ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7fe00001ull, 0x0ull}, 0, 1},
    {0x1e264020, "frinta s0, s1", {0x0ull, 0x0ull}, {0xffc00005ull, 0x0ull}, {0x0ull, 0x0ull}, {0xffc00005ull, 0x0ull}, 0, 0},
    {0x1e664020, "frinta d0, d1", {0x0ull, 0x0ull}, {0x7ff4000000000003ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7ffc000000000003ull, 0x0ull}, 0, 1},
    {0x1e664020, "frinta d0, d1", {0x0ull, 0x0ull}, {0xfff8000000000003ull, 0x0ull}, {0x0ull, 0x0ull}, {0xfff8000000000003ull, 0x0ull}, 0, 0},
    {0x6e218820, "frinta v0.4s, v1.4s", {0x0ull, 0x0ull}, {0x7fa000013f000000ull, 0x7fc00002ff800000ull}, {0x0ull, 0x0ull}, {0x7fe000013f800000ull, 0x7fc00002ff800000ull}, 0, 1},
    {0x6e218820, "frinta v0.4s, v1.4s", {0x0ull, 0x0ull}, {0x7fc000023f000000ull, 0x4b800000ff800000ull}, {0x0ull, 0x0ull}, {0x7fc000023f800000ull, 0x4b800000ff800000ull}, 0, 0},
    {0x4e218820, "frintn v0.4s, v1.4s", {0x0ull, 0x0ull}, {0x7fa0000140000000ull, 0x7fc00002ff800000ull}, {0x0ull, 0x0ull}, {0x7fe0000140000000ull, 0x7fc00002ff800000ull}, 0, 1},
    {0x4e218820, "frintn v0.4s, v1.4s", {0x0ull, 0x0ull}, {0x7fc0000240000000ull, 0x7fc00002ff800000ull}, {0x0ull, 0x0ull}, {0x7fc0000240000000ull, 0x7fc00002ff800000ull}, 0, 0},
    {0x4ea18820, "frintp v0.4s, v1.4s", {0x0ull, 0x0ull}, {0x7fa0000140000000ull, 0x7fc00002ff800000ull}, {0x0ull, 0x0ull}, {0x7fe0000140000000ull, 0x7fc00002ff800000ull}, 0, 1},
    {0x4ea18820, "frintp v0.4s, v1.4s", {0x0ull, 0x0ull}, {0x7fc0000240000000ull, 0x7fc00002ff800000ull}, {0x0ull, 0x0ull}, {0x7fc0000240000000ull, 0x7fc00002ff800000ull}, 0, 0},
    {0x4e219820, "frintm v0.4s, v1.4s", {0x0ull, 0x0ull}, {0x7fa0000140000000ull, 0x7fc00002ff800000ull}, {0x0ull, 0x0ull}, {0x7fe0000140000000ull, 0x7fc00002ff800000ull}, 0, 1},
    {0x4e219820, "frintm v0.4s, v1.4s", {0x0ull, 0x0ull}, {0x7fc0000240000000ull, 0x7fc00002ff800000ull}, {0x0ull, 0x0ull}, {0x7fc0000240000000ull, 0x7fc00002ff800000ull}, 0, 0},
    {0x4ea19820, "frintz v0.4s, v1.4s", {0x0ull, 0x0ull}, {0x7fa0000140000000ull, 0x7fc00002ff800000ull}, {0x0ull, 0x0ull}, {0x7fe0000140000000ull, 0x7fc00002ff800000ull}, 0, 1},
    {0x4ea19820, "frintz v0.4s, v1.4s", {0x0ull, 0x0ull}, {0x7fc0000240000000ull, 0x7fc00002ff800000ull}, {0x0ull, 0x0ull}, {0x7fc0000240000000ull, 0x7fc00002ff800000ull}, 0, 0},
    {0x6e219820, "frintx v0.4s, v1.4s", {0x0ull, 0x0ull}, {0x7fa0000140000000ull, 0x7fc00002ff800000ull}, {0x0ull, 0x0ull}, {0x7fe0000140000000ull, 0x7fc00002ff800000ull}, 0, 1},
    {0x6e219820, "frintx v0.4s, v1.4s", {0x0ull, 0x0ull}, {0x7fc0000240000000ull, 0x7fc00002ff800000ull}, {0x0ull, 0x0ull}, {0x7fc0000240000000ull, 0x7fc00002ff800000ull}, 0, 0},
    {0x6ea19820, "frinti v0.4s, v1.4s", {0x0ull, 0x0ull}, {0x7fa0000140000000ull, 0x7fc00002ff800000ull}, {0x0ull, 0x0ull}, {0x7fe0000140000000ull, 0x7fc00002ff800000ull}, 0, 1},
    {0x6ea19820, "frinti v0.4s, v1.4s", {0x0ull, 0x0ull}, {0x7fc0000240000000ull, 0x7fc00002ff800000ull}, {0x0ull, 0x0ull}, {0x7fc0000240000000ull, 0x7fc00002ff800000ull}, 0, 0},
    // flush to zero: a subnormal operand is a zero of its sign
    {0x5ea1d820, "frecpe s0, s1", {0x0ull, 0x0ull}, {0x80400000ull, 0x0ull}, {0x0ull, 0x0ull}, {0xff800000ull, 0x0ull}, kFz},
    {0x5ea1d820, "frecpe s0, s1", {0x0ull, 0x0ull}, {0xfec00000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x80000000ull, 0x0ull}, kFz},
    {0x5ea1d820, "frecpe s0, s1", {0x0ull, 0x0ull}, {0x00400000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7eff8000ull, 0x0ull}},
    {0x2ea1d820, "frsqrte v0.2s, v1.2s", {0x0ull, 0x0ull}, {0x8040000000400000ull, 0x0ull}, {0x0ull, 0x0ull}, {0xff8000007f800000ull, 0x0ull}, kFz},
    {0x7ee1d820, "frsqrte d0, d1", {0x0ull, 0x0ull}, {0x0008000000000000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7ff0000000000000ull, 0x0ull}, kFz},
    {0x5e22dc20, "fmulx s0, s1, s2", {0x0ull, 0x0ull}, {0x80000001ull, 0x0ull}, {0x7f800000ull, 0x0ull}, {0xc0000000ull, 0x0ull}, kFz},
    {0x5e22dc20, "fmulx s0, s1, s2", {0x0ull, 0x0ull}, {0x40000000ull, 0x0ull}, {0x40400000ull, 0x0ull}, {0x40c00000ull, 0x0ull}},
    {0x1e224820, "fmax s0, s1, s2", {0x0ull, 0x0ull}, {0x00000001ull, 0x0ull}, {0xbf800000ull, 0x0ull}, {0x0ull, 0x0ull}, kFz},
    {0x1e224820, "fmax s0, s1, s2", {0x0ull, 0x0ull}, {0x00000001ull, 0x0ull}, {0xbf800000ull, 0x0ull}, {0x1ull, 0x0ull}},
    {0x1e625820, "fmin d0, d1, d2", {0x0ull, 0x0ull}, {0x3ff0000000000000ull, 0x0ull}, {0x8000000000000001ull, 0x0ull}, {0x8000000000000000ull, 0x0ull}, kFz},
    // sums that wrap
    {0x0e621020, "saddw v0.4s, v1.4s, v2.4h", {0x0ull, 0x0ull}, {0x800000007fffffffull, 0x0ull}, {0xffff0001ull, 0x0ull}, {0x7fffffff80000000ull, 0x0ull}},
    {0x0ea21020, "saddw v0.2d, v1.2d, v2.2s", {0x0ull, 0x0ull}, {0x7fffffffffffffffull, 0x8000000000000000ull}, {0xffffffff00000001ull, 0x0ull}, {0x8000000000000000ull, 0x7fffffffffffffffull}},
    {0x0ea23020, "ssubw v0.2d, v1.2d, v2.2s", {0x0ull, 0x0ull}, {0x8000000000000000ull, 0x5ull}, {0x0000000100000001ull, 0x0ull}, {0x7fffffffffffffffull, 0x4ull}},
    {0x2e629420, "mls v0.4h, v1.4h, v2.4h", {0x0001000100010001ull, 0x0ull}, {0xffffffff80008000ull, 0x0ull}, {0xffff0002ffff0001ull, 0x0ull}, {0x0000000380018001ull, 0x0ull}},
    // saturation is marked (FPSR.QC), by packed instructions and by the elements alone; a sum that just fits is not
    {0x4e620c20, "sqadd v0.8h, v1.8h, v2.8h", {0x0ull, 0x0ull}, {0x7fff7ffe00018000ull, 0x0ull}, {0x1000100018000ull, 0x0ull}, {0x7fff7fff00028000ull, 0x0ull}, 0, kQc},
    {0x4e620c20, "sqadd v0.8h, v1.8h, v2.8h", {0x0ull, 0x0ull}, {0x7ffe7ffe00018000ull, 0x0ull}, {0x1000100010001ull, 0x0ull}, {0x7fff7fff00028001ull, 0x0ull}, 0, 0},
    {0x0e220c20, "sqadd v0.8b, v1.8b, v2.8b", {0x0ull, 0x0ull}, {0x1ull, 0x7full}, {0x2ull, 0x7full}, {0x3ull, 0x0ull}, 0, 0},
    {0x2e222c20, "uqsub v0.8b, v1.8b, v2.8b", {0x0ull, 0x0ull}, {0x503ull, 0x0ull}, {0x504ull, 0x0ull}, {0x0ull, 0x0ull}, 0, kQc},
    {0x4ea20c20, "sqadd v0.4s, v1.4s, v2.4s", {0x0ull, 0x0ull}, {0x7fffffff00000001ull, 0x0ull}, {0x100000001ull, 0x0ull}, {0x7fffffff00000002ull, 0x0ull}, 0, kQc},
    {0x4ee22c20, "sqsub v0.2d, v1.2d, v2.2d", {0x0ull, 0x0ull}, {0x5ull, 0x8000000000000000ull}, {0x3ull, 0x0ull}, {0x2ull, 0x8000000000000000ull}, 0, 0},
    {0x0e214820, "sqxtn v0.8b, v1.8h", {0x0ull, 0x0ull}, {0x17fff80007fffffull, 0x0ull}, {0x0ull, 0x0ull}, {0x7f807fffull, 0x0ull}, 0, kQc},
    {0x0e214820, "sqxtn v0.8b, v1.8h", {0x0ull, 0x0ull}, {0xff80007fffffull, 0x0ull}, {0x0ull, 0x0ull}, {0x807fffull, 0x0ull}, 0, 0},
    {0x2e214820, "uqxtn v0.8b, v1.8h", {0x0ull, 0x0ull}, {0x100ull, 0x0ull}, {0x0ull, 0x0ull}, {0xffull, 0x0ull}, 0, kQc},
    {0x0f0f9420, "sqshrn v0.8b, v1.8h, #1", {0x0ull, 0x0ull}, {0xfe0100ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7f7full, 0x0ull}, 0, kQc},
    {0x0e628420, "add v0.4h, v1.4h, v2.4h", {0x0ull, 0x0ull}, {0x7fffull, 0x0ull}, {0x1ull, 0x0ull}, {0x8000ull, 0x0ull}, 0, 0},
    {0x2e428420, "sqrdmlah v0.4h, v1.4h, v2.4h", {0x7fffull, 0x0ull}, {0x4000ull, 0x0ull}, {0x4000ull, 0x0ull}, {0x7fffull, 0x0ull}, 0, kQc},
    // default NaNs (FPCR.DN)
    {0x1e222820, "fadd s0, s1, s2", {0x0ull, 0x0ull}, {0xffc12345ull, 0x0ull}, {0x3f800000ull, 0x0ull}, {0x7fc00000ull, 0x0ull}, kDn, 0},
    {0x1e222820, "fadd s0, s1, s2", {0x0ull, 0x0ull}, {0xff812345ull, 0x0ull}, {0x3f800000ull, 0x0ull}, {0x7fc00000ull, 0x0ull}, kDn, 1},
    {0x1e224820, "fmax s0, s1, s2", {0x0ull, 0x0ull}, {0xffc12345ull, 0x0ull}, {0x3f800000ull, 0x0ull}, {0x7fc00000ull, 0x0ull}, kDn, 0},
    {0x1e226820, "fmaxnm s0, s1, s2", {0x0ull, 0x0ull}, {0xffc12345ull, 0x0ull}, {0x3f800000ull, 0x0ull}, {0x3f800000ull, 0x0ull}, kDn, 0},
    {0x1e22c020, "fcvt d0, s1", {0x0ull, 0x0ull}, {0xff812345ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7ff8000000000000ull, 0x0ull}, kDn, 1},
    {0x1e624020, "fcvt s0, d1", {0x0ull, 0x0ull}, {0xfff8123400000000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7fc00000ull, 0x0ull}, kDn, 0},
    {0x1e214020, "fneg s0, s1", {0x0ull, 0x0ull}, {0xffc12345ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7fc12345ull, 0x0ull}, kDn, 0},
    {0x4e421420, "fadd v0.8h, v1.8h, v2.8h", {0x0ull, 0x0ull}, {0xfe017c01ull, 0x0ull}, {0x3c003c00ull, 0x0ull}, {0x7e007e00ull, 0x0ull}, kDn, 1},
    {0x1ee24020, "fcvt s0, h1", {0x0ull, 0x0ull}, {0xfe01ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7fc00000ull, 0x0ull}, kDn, 0},
    // an invalid product beside a quiet NaN: the default NaN, and the mark
    {0x1f020020, "fmadd s0, s1, s2, s0", {0x7fc00abcull, 0x0ull}, {0x0ull, 0x0ull}, {0x7f800000ull, 0x0ull}, {0x7fc00000ull, 0x0ull}, 0, 1},
    // alternative half precision (FPCR.AHP): no infinities, no NaNs, 131008 the largest number
    {0x0e216820, "fcvtn v0.4h, v1.4s", {0x0ull, 0x0ull}, {0x47ffe00047800000ull, 0xff8000007fc00001ull}, {0x0ull, 0x0ull}, {0xffff00007fff7c00ull, 0x0ull}, kAhp, 1},
    {0x0e216820, "fcvtn v0.4h, v1.4s", {0x0ull, 0x0ull}, {0x47ffe00047800000ull, 0xc78000003f800000ull}, {0x0ull, 0x0ull}, {0xfc003c007fff7c00ull, 0x0ull}, kAhp, 0},
    {0x0e217820, "fcvtl v0.4s, v1.4h", {0x0ull, 0x0ull}, {0xfc003c007fff7c00ull, 0x0ull}, {0x0ull, 0x0ull}, {0x47ffe00047800000ull, 0xc78000003f800000ull}, kAhp, 0},
    {0x1ee2c020, "fcvt d0, h1", {0x0ull, 0x0ull}, {0x7fffull, 0x0ull}, {0x0ull, 0x0ull}, {0x40fffc0000000000ull, 0x0ull}, kAhp, 0},
    {0x1e63c020, "fcvt h0, d1", {0x0ull, 0x0ull}, {0x4100000000000000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7fffull, 0x0ull}, kAhp, 1},
    // the marks of the estimates and of the double to half conversion
    {0x5ea1d820, "frecpe s0, s1", {0x0ull, 0x0ull}, {0x0ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7f800000ull, 0x0ull}, 0, 2},
    {0x5ea1d820, "frecpe s0, s1", {0x0ull, 0x0ull}, {0x1ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7f800000ull, 0x0ull}, 0, 0x14},
    {0x5ea1d820, "frecpe s0, s1", {0x0ull, 0x0ull}, {0x1ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7f7fffffull, 0x0ull}, kDown, 0x14},
    {0x5ea1d820, "frecpe s0, s1", {0x0ull, 0x0ull}, {0x7f000000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x0ull, 0x0ull}, kFz, 8},
    {0x7ea1d820, "frsqrte s0, s1", {0x0ull, 0x0ull}, {0xbf800000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7fc00000ull, 0x0ull}, 0, 1},
    {0x7ea1d820, "frsqrte s0, s1", {0x0ull, 0x0ull}, {0x80000000ull, 0x0ull}, {0x0ull, 0x0ull}, {0xff800000ull, 0x0ull}, 0, 2},
    {0x1e63c020, "fcvt h0, d1", {0x0ull, 0x0ull}, {0x3ff0000000000001ull, 0x0ull}, {0x0ull, 0x0ull}, {0x3c00ull, 0x0ull}, 0, 0x10},
    {0x1e63c020, "fcvt h0, d1", {0x0ull, 0x0ull}, {0x40f0000000000000ull, 0x0ull}, {0x0ull, 0x0ull}, {0x7c00ull, 0x0ull}, 0, 0x14},
    {0x1e63c020, "fcvt h0, d1", {0x0ull, 0x0ull}, {0x3e00000000000001ull, 0x0ull}, {0x0ull, 0x0ull}, {0x0ull, 0x0ull}, 0, 0x18},
};

enum Op { kAdd, kSub, kMul, kDiv, kMla, kMls, kRecps, kRsqrts };
static const struct { Op op; uint16_t d, a, b, want; } kValues[] = {
#include "half_values.inc"
};

static void same(const char* what, const V128& got, const V128& want) {
    ++g_checks;
    if (!memcmp(&got, &want, 16)) return;
    ++g_failures;
    printf("FAIL %s: %016llx %016llx, not %016llx %016llx\n", what, (unsigned long long)got.d[1], (unsigned long long)got.d[0], (unsigned long long)want.d[1], (unsigned long long)want.d[0]);
}

int main() {
    size_t i = 0;
    for (const Row& r : kRows) {
        Ctx c;
        memset(&c, 0, sizeof c);
        memcpy(&c.v[0], r.v0, 16);
        memcpy(&c.v[1], r.v1, 16);
        memcpy(&c.v[2], r.v2, 16);
        c.x[1] = r.v1[0];                                // for the forms that read W1 or X1
        V128 want;
        memcpy(&want, r.want, 16);
        nx_set_fpcr(&c, r.fpcr);
        nx_set_fpsr(&c, 0);
        g_steps[i++](&c);
        const uint64_t flags = nx_get_fpsr(&c);
        nx_set_fpcr(&c, 0);
        if (r.flags >= 0) {
            ++g_checks;
            if (NX_HAS_FLAGS && (flags & 0x0800009f) != static_cast<uint64_t>(r.flags)) {
                ++g_failures;
                printf("FAIL %s: FPSR %llx, not %x\n", r.text, (unsigned long long)flags, r.flags);
            }
        }
        if ((r.word & 0x7f20fc00) == 0x1e200000 && (r.word >> 16 & 6) != 2) c.v[0].d[0] = c.x[0];
        same(r.text, c.v[0], want);
    }
    const char* names[] = {"half add", "half subtract", "half multiply", "half divide", "half multiply-add", "half multiply-subtract", "half FRECPS", "half FRSQRTS"};
    for (const auto& v : kValues) {
        const V128 d = nx::h_dup(v.d), a = nx::h_dup(v.a), b = nx::h_dup(v.b), want = nx::h_dup(v.want);
        V128 r;
        switch (v.op) {
            case kAdd: r = nx::h_arith<8, nx::H_ADD>(a, b); same(names[v.op], nx::h_zip<8>(a, b, nx::h_add), want); break;
            case kSub: r = nx::h_arith<8, nx::H_SUB>(a, b); same(names[v.op], nx::h_zip<8>(a, b, nx::h_sub), want); break;
            case kMul: r = nx::h_arith<8, nx::H_MUL>(a, b); same(names[v.op], nx::h_zip<8>(a, b, nx::h_mul), want); break;
            case kDiv: r = nx::h_arith<8, nx::H_DIV>(a, b); same(names[v.op], nx::h_zip<8>(a, b, nx::h_div), want); break;
            case kMla: r = nx::h_acc<8>(d, a, b, nx::h_mla); break;
            case kMls: r = nx::h_acc<8>(d, a, b, nx::h_mls); break;
            case kRecps: r = nx::h_zip<8>(a, b, nx::h_recps); break;
            default: r = nx::h_zip<8>(a, b, nx::h_rsqrts); break;
        }
        same(names[v.op], r, want);
    }
    printf("%d checks: %d failed\n", g_checks, g_failures);
    return g_failures != 0;
}
