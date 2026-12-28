// SPDX-License-Identifier: GPL-3.0-or-later
// The flags of a function in a local (nxrecomp/flags.py) against the flags in the Ctx: every condition of every kind of compare over the values
// that matter, and the random functions of flag_programs.py, lifted both ways and run on the same registers.
#include "nxrecomp/cxx.h"
#include <cmath>
#include <cstdio>
#include <cstring>

static int g_checks, g_failures;
extern "C" {
uint64_t nx_ex_gen[NX_EX_SLOTS];
void call_indirect(Ctx*, uint64_t) { ++g_failures; }
void host_import(Ctx*, uint32_t) {}
void guest_trap(const char* what, uint64_t a) { std::printf("trap: %s %llx\n", what, static_cast<unsigned long long>(a)); ++g_failures; }
void guest_unimpl(uint64_t, uint32_t insn, const char*) { std::printf("not translated: %08x\n", insn); ++g_failures; }
void guest_svc(Ctx*, uint32_t) {}
uint64_t guest_mrs(Ctx*, uint32_t) { return 0; }
void guest_msr(Ctx*, uint32_t, uint64_t) {}
void stx_diag(Ctx*, uint64_t, uint64_t, uint64_t, uint64_t, int) {}
}

#include "flag_programs.inc"

static const uint64_t kValues[] = {0, 1, 2, 0x7fffffff, 0x80000000, 0x80000001, 0xffffffff, 0x100000000, 0x7fffffffffffffff, 0x8000000000000000,
                                   0x8000000000000001, 0xfffffffffffffffe, 0xffffffffffffffff, 0x123456789abcdef0};
static const double kNumbers[] = {0.0, -0.0, 1.0, -1.0, 1e-310, INFINITY, -INFINITY, NAN};

static void same(bool ok, const char* what, int cc, uint64_t a, uint64_t b) {
    ++g_checks;
    if (ok || ++g_failures > 20) return;
    std::printf("FAIL %s, condition %d: %llx, %llx\n", what, cc, static_cast<unsigned long long>(a), static_cast<unsigned long long>(b));
}

#define KIND(kind, write_ctx, write_f)                                                                      \
    do {                                                                                                    \
        Ctx c{};                                                                                            \
        NxFlags F{};                                                                                        \
        const auto r = write_ctx;                                                                           \
        const auto s = write_f;                                                                             \
        same(r == s, #kind " result", -1, a, b);                                                            \
        for (int cc = 0; cc < 14; cc++) same(!!cond(&c, cc) == !!fc_##kind(&F, cc), #kind, cc, a, b);       \
        same(nz_of(&c) == fnz_##kind(&F), #kind " packed", -1, a, b);                                       \
    } while (0)

static void kinds() {
    for (uint64_t a : kValues)
        for (uint64_t b : kValues) {
            const uint32_t a32 = static_cast<uint32_t>(a), b32 = static_cast<uint32_t>(b);
            KIND(sub64, adds64(&c, a, ~b, 1), fsub64(&F, a, b));
            KIND(sub32, adds32(&c, a32, ~b32, 1), fsub32(&F, a32, b32));
            KIND(add64, adds64(&c, a, b, 0), fadd64(&F, a, b));
            KIND(add32, adds32(&c, a32, b32, 0), fadd32(&F, a32, b32));
            KIND(logic64, logic64(&c, a & b), flogic64(&F, a & b));
            KIND(logic32, logic32(&c, a32 & b32), flogic32(&F, a32 & b32));
            KIND(nz, logic64(&c, a & b), flogic64_nz(&F, a & b));
            KIND(nz, logic32(&c, a32 & b32), flogic32_nz(&F, a32 & b32));
            for (uint32_t cin = 0; cin < 2; cin++) {
                KIND(nz, adds64(&c, a, b, cin), fadc64(&F, a, b, cin));
                KIND(nz, adds32(&c, a32, b32, cin), fadc32(&F, a32, b32, cin));
            }
        }
    for (double x : kNumbers)
        for (double y : kNumbers) {
            const uint64_t a = 0, b = 0;
            KIND(fp, (fcmp(&c, x, y), 0), (fcmp_f(&F, x, y), 0));
        }
}

static void programs() {
    uint64_t seed = 0x9e3779b97f4a7c15ull;
    const auto next = [&] { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return seed; };
    int n = 0;
    for (const auto& p : kPrograms) {
        for (int run = 0; run < 200; run++) {
            Ctx a{};
            for (int i = 0; i < 8; i++) a.x[i] = next() & 1 ? kValues[next() % (sizeof kValues / 8)] : next();
            for (int i = 0; i < 4; i++) {
                const double d = kNumbers[next() % 8];
                std::memcpy(&a.v[i], &d, 8);
                if (next() & 1) { const float f = static_cast<float>(d); std::memcpy(&a.v[i], &f, 4); }
            }
            a.x[15] = 1 + next() % 4;
            set_nzcv(&a, static_cast<int>(next() & 15));
            Ctx b = a;
            p.ctx(&a);
            p.local(&b);
            for (int i = 0; i < 16; i++) same(a.x[i] == b.x[i], "program", n, static_cast<uint64_t>(i), static_cast<uint64_t>(run));
        }
        ++n;
    }
}

int main() {
    kinds();
    programs();
    std::printf("%d checks: %d failed\n", g_checks, g_failures);
    return g_failures != 0;
}
