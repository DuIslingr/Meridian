// SPDX-License-Identifier: GPL-3.0-or-later
// SM4, SHA-512 and SHA-3 instructions, each lifted on its own by lift_cases.py and run through the worked examples of their standards; and what
// the game reads in FPSR after arithmetic (nx_get_fpsr, ctx.h).
#include "nxrecomp/cxx.h"
#include <cstdio>

using Step = void (*)(Ctx*);
static uint64_t g_next;
static int g_failures;
extern "C" uint64_t nx_ex_gen[NX_EX_SLOTS];
extern "C" void guest_unimpl(uint64_t, uint32_t insn, const char*) { ++g_failures; printf("FAIL %08x is not translated\n", insn); }
#include "crypto_steps.inc"

enum Op { kSm4eKey, kSm4e, kSha512h, kSha512h2, kSha512su0, kSha512su1, kEor3, kBcax, kXar, kRax1, kFdiv, kFrintx, kFrinti, kFmul, kReadFpsr, kWriteFpsr, kOps };
[[maybe_unused]] static const struct { uint32_t word; const char* text; } kWords[] = {
    {0xce62c820, "sm4ekey v0.4s, v1.4s, v2.4s"},
    {0xcec08420, "sm4e v0.4s, v1.4s"},
    {0xce628020, "sha512h q0, q1, v2.2d"},
    {0xce628420, "sha512h2 q0, q1, v2.2d"},
    {0xcec08020, "sha512su0 v0.2d, v1.2d"},
    {0xce628820, "sha512su1 v0.2d, v1.2d, v2.2d"},
    {0xce020c20, "eor3 v0.16b, v1.16b, v2.16b, v3.16b"},
    {0xce220c20, "bcax v0.16b, v1.16b, v2.16b, v3.16b"},
    {0xce82ac20, "xar v0.2d, v1.2d, v2.2d, #43"},
    {0xce628c20, "rax1 v0.2d, v1.2d, v2.2d"},
    {0x1e621820, "fdiv d0, d1, d2"},
    {0x1e674020, "frintx d0, d1"},
    {0x1e67c020, "frinti d0, d1"},
    {0x1e620820, "fmul d0, d1, d2"},
    {0xd53b4420, "mrs x0, fpsr"},
    {0xd51b4421, "msr fpsr, x1"},
};
static_assert(sizeof kWords / sizeof kWords[0] == kOps);

static Ctx g_ctx;
static V128 pair(uint64_t lo, uint64_t hi) { V128 r; r.u64[0] = lo, r.u64[1] = hi; return r; }
static void step(Op op) { Step volatile s = g_steps[op]; s(&g_ctx); }          // volatile: the compiler must not work the result out itself
static V128 run(Op op, V128 d, V128 n, V128 m = {}, V128 a = {}) {
    g_ctx.v[0] = d, g_ctx.v[1] = n, g_ctx.v[2] = m, g_ctx.v[3] = a;
    step(op);
    return g_ctx.v[0];
}
static void expect(const char* what, uint64_t got, uint64_t want) {
    if (got != want) ++g_failures, printf("FAIL %s: %016llx, expected %016llx\n", what, (unsigned long long)got, (unsigned long long)want);
}

static void sm4() {      // GB/T 32907-2016, example 1: key and text are the same
    const uint32_t text[4] = {0x01234567, 0x89abcdef, 0xfedcba98, 0x76543210}, fk[4] = {0xa3b1bac6, 0x56aa3350, 0x677d9197, 0xb27022dc};
    const uint32_t want[4] = {0x681edf34, 0xd206965e, 0x86b3e94f, 0x536e4246};
    V128 key, state;
    for (int i = 0; i < 4; i++) key.u32[i] = text[i] ^ fk[i], state.u32[i] = text[i];
    for (int r = 0; r < 8; r++) {
        V128 ck;
        for (int i = 0; i < 4; i++) {
            ck.u32[i] = 0;
            for (int j = 0; j < 4; j++) ck.u32[i] = ck.u32[i] << 8 | ((16 * r + 4 * i + j) * 7 & 255);
        }
        key = run(kSm4eKey, pair(~0ull, ~0ull), key, ck);
        state = run(kSm4e, state, key);
    }
    for (int i = 0; i < 4; i++) expect("SM4", state.u32[3 - i], want[i]);
}

static const uint64_t kK[80] = {
    0x428a2f98d728ae22ull, 0x7137449123ef65cdull, 0xb5c0fbcfec4d3b2full, 0xe9b5dba58189dbbcull, 0x3956c25bf348b538ull, 0x59f111f1b605d019ull,
    0x923f82a4af194f9bull, 0xab1c5ed5da6d8118ull, 0xd807aa98a3030242ull, 0x12835b0145706fbeull, 0x243185be4ee4b28cull, 0x550c7dc3d5ffb4e2ull,
    0x72be5d74f27b896full, 0x80deb1fe3b1696b1ull, 0x9bdc06a725c71235ull, 0xc19bf174cf692694ull, 0xe49b69c19ef14ad2ull, 0xefbe4786384f25e3ull,
    0x0fc19dc68b8cd5b5ull, 0x240ca1cc77ac9c65ull, 0x2de92c6f592b0275ull, 0x4a7484aa6ea6e483ull, 0x5cb0a9dcbd41fbd4ull, 0x76f988da831153b5ull,
    0x983e5152ee66dfabull, 0xa831c66d2db43210ull, 0xb00327c898fb213full, 0xbf597fc7beef0ee4ull, 0xc6e00bf33da88fc2ull, 0xd5a79147930aa725ull,
    0x06ca6351e003826full, 0x142929670a0e6e70ull, 0x27b70a8546d22ffcull, 0x2e1b21385c26c926ull, 0x4d2c6dfc5ac42aedull, 0x53380d139d95b3dfull,
    0x650a73548baf63deull, 0x766a0abb3c77b2a8ull, 0x81c2c92e47edaee6ull, 0x92722c851482353bull, 0xa2bfe8a14cf10364ull, 0xa81a664bbc423001ull,
    0xc24b8b70d0f89791ull, 0xc76c51a30654be30ull, 0xd192e819d6ef5218ull, 0xd69906245565a910ull, 0xf40e35855771202aull, 0x106aa07032bbd1b8ull,
    0x19a4c116b8d2d0c8ull, 0x1e376c085141ab53ull, 0x2748774cdf8eeb99ull, 0x34b0bcb5e19b48a8ull, 0x391c0cb3c5c95a63ull, 0x4ed8aa4ae3418acbull,
    0x5b9cca4f7763e373ull, 0x682e6ff3d6b2b8a3ull, 0x748f82ee5defb2fcull, 0x78a5636f43172f60ull, 0x84c87814a1f0ab72ull, 0x8cc702081a6439ecull,
    0x90befffa23631e28ull, 0xa4506cebde82bde9ull, 0xbef9a3f7b2c67915ull, 0xc67178f2e372532bull, 0xca273eceea26619cull, 0xd186b8c721c0c207ull,
    0xeada7dd6cde0eb1eull, 0xf57d4f7fee6ed178ull, 0x06f067aa72176fbaull, 0x0a637dc5a2c898a6ull, 0x113f9804bef90daeull, 0x1b710b35131c471bull,
    0x28db77f523047d84ull, 0x32caab7b40c72493ull, 0x3c9ebe0a15c9bebcull, 0x431d67c49c100d4cull, 0x4cc5d4becb3e42b6ull, 0x597f299cfc657e2aull,
    0x5fcb6fab3ad6faecull, 0x6c44198c4a475817ull};
static const uint64_t kH[8] = {
    0x6a09e667f3bcc908ull, 0xbb67ae8584caa73bull, 0x3c6ef372fe94f82bull, 0xa54ff53a5f1d36f1ull, 0x510e527fade682d1ull, 0x9b05688c2b3e6c1full,
    0x1f83d9abfb41bd6bull, 0x5be0cd19137e2179ull};

static void sha512() {   // FIPS 180-4, "abc"
    const uint64_t want[8] = {0xddaf35a193617abaull, 0xcc417349ae204131ull, 0x12e6fa4e89a97ea2ull, 0x0a9eeee64b55d39aull,
                              0x2192992a274fc1a8ull, 0x36ba3c23a3feebbdull, 0x454d4423643ce80eull, 0x2a9ac94fa54ca49full};
    V128 w[8] = {}, s[5];
    w[0].u64[0] = 0x6162638000000000ull, w[7].u64[1] = 24;
    for (int i = 0; i < 4; i++) s[i] = pair(kH[2 * i], kH[2 * i + 1]);
    static const int order[5][5] = {{0, 1, 2, 3, 4}, {3, 0, 4, 2, 1}, {2, 3, 1, 4, 0}, {4, 2, 0, 1, 3}, {1, 4, 3, 0, 2}};
    for (int r = 0; r < 40; r++) {
        const int* o = order[r % 5];
        V128 &a = s[o[0]], &b = s[o[1]], &c = s[o[2]], &d = s[o[3]], &e = s[o[4]], &m = w[r & 7];
        const V128 next = w[r + 1 & 7], old = pair(w[r + 4 & 7].u64[1], w[r + 5 & 7].u64[0]);
        d.u64[0] += m.u64[1] + kK[2 * r + 1], d.u64[1] += m.u64[0] + kK[2 * r];
        d = run(kSha512h, d, pair(c.u64[1], d.u64[0] - m.u64[1] - kK[2 * r + 1]), pair(b.u64[1], c.u64[0]));
        if (r < 32) m = run(kSha512su1, run(kSha512su0, m, next), w[r + 7 & 7], old);
        for (int k = 0; k < 2; k++) e.u64[k] = b.u64[k] + d.u64[k];
        d = run(kSha512h2, d, b, a);
    }
    for (int i = 0; i < 8; i++) expect("SHA-512", s[i / 2].u64[i & 1] + kH[i], want[i]);
}

static void sha3() {
    const V128 n = pair(0x0123456789abcdefull, 0xfedcba9876543210ull), m = pair(0xff00ff00ff00ff00ull, 1), a = pair(0x0f0f0f0f0f0f0f0full, ~0ull);
    V128 r = run(kEor3, n, n, m, a);
    expect("eor3 low", r.u64[0], 0x0123456789abcdefull ^ 0xff00ff00ff00ff00ull ^ 0x0f0f0f0f0f0f0f0full);
    expect("eor3 high", r.u64[1], 0x0123456789abcdeeull);
    r = run(kBcax, n, n, m, a);
    expect("bcax low", r.u64[0], 0x0123456789abcdefull ^ 0xf000f000f000f000ull);
    expect("bcax high", r.u64[1], 0xfedcba9876543210ull);
    r = run(kXar, n, pair(1ull << 43, 3), pair(0, 1));
    expect("xar low", r.u64[0], 1);
    expect("xar high", r.u64[1], 2ull << 21);
    r = run(kRax1, n, pair(1, 0), m);
    expect("rax1 low", r.u64[0], 0xfe01fe01fe01fe01ull ^ 1);
    expect("rax1 high", r.u64[1], 2);
}

static uint64_t flags(Op op, double n, double m) {
    g_ctx.x[1] = 0;
    step(kWriteFpsr);
    V128 a = pair(0, 0), b = a;
    a.df[0] = n, b.df[0] = m;
    run(op, a, a, b);
    step(kReadFpsr);
    return g_ctx.x[0];
}

static void fpsr() {
#ifdef NX_X86_VEC
    expect("1 / 3 is inexact", flags(kFdiv, 1, 3), 0x10);
    expect("4 / 2 is exact", flags(kFdiv, 4, 2), 0);
    expect("1 / 0 divides by zero", flags(kFdiv, 1, 0), 2);
    expect("0 / 0 is invalid", flags(kFdiv, 0, 0), 1);
    expect("overflow", flags(kFmul, 1e300, 1e300), 0x14);
    expect("underflow", flags(kFmul, 1e-200, 1e-200), 0x18);
    expect("frintx 1.5 is inexact", flags(kFrintx, 1.5, 0), 0x10);
    expect("frinti says nothing", flags(kFrinti, 1.5, 0), 0);
    expect("frintx 2 is exact", flags(kFrintx, 2, 0), 0);
#endif
    g_ctx.x[1] = ~0ull;                                  // what is written comes back, in the bits there are
    step(kWriteFpsr);
    step(kReadFpsr);
    expect("written flags", g_ctx.x[0], 0xf800009full);
}

int main() {
    sm4();
    sha512();
    sha3();
    fpsr();
    printf("%d failed\n", g_failures);
    return g_failures != 0;
}
