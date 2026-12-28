// SPDX-License-Identifier: GPL-3.0-or-later
// The Switch 2 processor's additions (nxrecomp/cxx_a78.h): each instruction lifted on its own by lift_cases.py, against results worked out by hand
// from the Arm manual, and the half-precision arithmetic against exact rational arithmetic (half_values.py).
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
    uint64_t v0[2], v1[2], v2[2], want[2];               // low half first; the result is in v0
};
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
        V128 want;
        memcpy(&want, r.want, 16);
        g_steps[i++](&c);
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
