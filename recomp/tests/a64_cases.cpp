// SPDX-License-Identifier: GPL-3.0-or-later
// Lifted instructions against the registers, flags and memory an AArch64 processor leaves: the 108 cases of a64_ported_cases.h (Eden's and
// dynarmic's tests, in ScarletNX' form, which checks them against QEMU), its minimum / maximum table and its conversions. Each word is lifted
// on its own by lift_cases.py; guest addresses are moved into a buffer through NX_HOST. After ScarletNX tests/a64_ported.c (GPL-3.0-or-later).
#include <cstdint>
static uintptr_t host_of(uint64_t a);
#define NX_HOST(a) host_of(a)
#include "nxrecomp/cxx.h"
#include "a64_ported_cases.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

using Step = void (*)(Ctx*);
static constexpr uint64_t kCode = 0x10000;               // behind the window at 0 that most cases have
static constexpr uint64_t kWindow = 0x4000;              // a case's memory, at its base
static constexpr uint32_t kFz = 1u << 24, kDn = 1u << 25;

static uint64_t g_next, g_base;
alignas(4096) static uint8_t g_mem[kCode + 0x1000];
alignas(16) static uint8_t g_outside[256];
static const char* g_name = "";
static int g_checks, g_failures, g_gaps;

// What the lifter is known not to do (recomp/docs/GAPS.md): these checks must fail. One that passes is taken off the list.
static const std::pair<const char*, const char*> kGaps[] = {
#include "a64_gaps.inc"
};
static bool g_gap_seen[sizeof kGaps / sizeof kGaps[0] + 1];

static void expect(bool ok, const char* what, uint64_t got, uint64_t want) {
    ++g_checks;
    if (ok) return;
    for (size_t i = 0; i < sizeof kGaps / sizeof kGaps[0]; i++)
        if ((!*kGaps[i].first || !strcmp(kGaps[i].first, g_name)) && !strcmp(kGaps[i].second, what)) {
            g_gap_seen[i] = true;
            ++g_gaps;
            return;
        }
    ++g_failures;
    printf("FAIL %s: %s is %016llx, not %016llx\n", g_name, what, static_cast<unsigned long long>(got), static_cast<unsigned long long>(want));
}

static uint8_t* at(uint64_t a, uint64_t n) {
    if (a - g_base < sizeof g_mem && a - g_base + n <= sizeof g_mem) return g_mem + (a - g_base);
    return nullptr;
}
static uintptr_t host_of(uint64_t a) {
    if (uint8_t* p = at(a, 1)) return reinterpret_cast<uintptr_t>(p);
    expect(false, "an address outside the case's memory", a, g_base);
    return reinterpret_cast<uintptr_t>(g_outside);
}

extern "C" {
uint64_t nx_ex_gen[NX_EX_SLOTS];
void call_indirect(Ctx*, uint64_t a) { g_next = a; }
void host_import(Ctx*, uint32_t) {}
void guest_trap(const char* what, uint64_t a) { expect(false, what, a, 0); }
void guest_unimpl(uint64_t, uint32_t insn, const char*) { expect(false, "an instruction that is not translated", insn, 0); }
void guest_svc(Ctx*, uint32_t n) { expect(false, "a system call", n, 0); }
uint64_t guest_mrs(Ctx*, uint32_t) { return 0; }
void guest_msr(Ctx*, uint32_t, uint64_t) {}
void stx_diag(Ctx*, uint64_t, uint64_t, uint64_t, uint64_t, int) {}
}

#include "a64_steps.inc"

enum Seed { kAddress, kZero, kNoZero };
static void memory(uint64_t base, Seed seed) {
    g_base = base;
    memset(g_mem, 0, sizeof g_mem);
    for (uint64_t i = 0; i < kWindow; i++)
        g_mem[i] = seed == kZero ? 0 : seed == kAddress ? static_cast<uint8_t>(base + i) : static_cast<uint8_t>(0x80 | static_cast<uint32_t>(i * 0x9E3779B1u) >> 25);
}

static Ctx fresh() {
    _mm_setcsr(0x1f80);
    fp_dn_put(0);
    Ctx c;
    memset(&c, 0, sizeof c);
    c.ex_addr = ~0ull;
    return c;
}

static int script() {
    constexpr int kFlagsShift = 28;
    std::vector<uint32_t> words;
    size_t step = 0, first = 0;                          // of all words; of the case
    std::vector<uint8_t> want_mem(kWindow);
    Ctx c = fresh(), want = c;
    uint64_t pc = 0;
    int cases = 0;
    char what[64];
    for (const SnxA64pOp* op = snx_a64p_script; op->op != SNX_A64P_OP_END; ++op) {
        switch (op->op) {
            case SNX_A64P_OP_CASE:
                g_name = op->text;
                c = fresh();
                memory(0, kAddress);
                first = step;
                words.clear();
                ++cases;
                break;
            case SNX_A64P_OP_CODE: words.push_back(static_cast<uint32_t>(op->a)); ++step; break;
            case SNX_A64P_OP_SET_X: c.x[op->reg] = op->a; break;
            case SNX_A64P_OP_SET_V: c.v[op->reg].d[0] = op->a; c.v[op->reg].d[1] = op->b; break;
            case SNX_A64P_OP_SET_FPCR: nx_set_fpcr(&c, op->a & 0x07C00000u); break;
            case SNX_A64P_OP_SET_FPSR: nx_set_fpsr(&c, op->a & 0xF800009Fu); break;
            case SNX_A64P_OP_SET_NZCV: set_nzcv(&c, static_cast<int>(op->a >> kFlagsShift)); break;
            case SNX_A64P_OP_CLEAR_V: memset(c.v, 0, sizeof c.v); break;
            case SNX_A64P_OP_MEMORY: memory(op->a, op->reg ? kZero : kAddress); break;
            case SNX_A64P_OP_SET_MEM: memcpy(at(op->a, strlen(op->text) + 1), op->text, strlen(op->text) + 1); break;
            case SNX_A64P_OP_RUN:
                if (!g_base) memcpy(g_mem + kCode, words.data(), words.size() * 4);      // a literal is read from the code
                pc = kCode + op->a;
                for (uint64_t t = 0; t < op->b; ++t) {
                    if (pc < kCode || (pc & 3) || (pc - kCode) / 4 >= words.size()) break;
                    g_script_steps[first + (pc - kCode) / 4](&c);
                    pc = g_next;
                }
                break;
            case SNX_A64P_OP_X:
                snprintf(what, sizeof what, "X%u", op->reg);
                expect((c.x[op->reg] & op->b) == op->a, what, c.x[op->reg] & op->b, op->a);
                break;
            case SNX_A64P_OP_V:
                snprintf(what, sizeof what, "V%u low", op->reg);
                expect(c.v[op->reg].d[0] == op->a, what, c.v[op->reg].d[0], op->a);
                snprintf(what, sizeof what, "V%u high", op->reg);
                expect(c.v[op->reg].d[1] == op->b, what, c.v[op->reg].d[1], op->b);
                break;
            case SNX_A64P_OP_PC: {
                const uint64_t off = pc - kCode < 0x10000 ? pc - kCode : pc;
                expect(off == op->a, "PC", off, op->a);
                break;
            }
            case SNX_A64P_OP_FPSR: expect((nx_get_fpsr(&c) & op->b) == op->a, "FPSR", nx_get_fpsr(&c) & op->b, op->a); break;
            case SNX_A64P_OP_NZCV: expect(get_nzcv(&c) == op->a, "NZCV", get_nzcv(&c), op->a); break;
            case SNX_A64P_OP_MEM64: {
                uint64_t v = 0;
                memcpy(&v, at(op->a, 8), 8);
                expect(v == op->b, "memory", v, op->b);
                break;
            }
            case SNX_A64P_OP_MEM_SAME: expect(!memcmp(at(op->a, op->reg), at(op->b, op->reg), op->reg), "the copied bytes", 0, 1); break;
            case SNX_A64P_OP_PRESET:
                memory(0, kNoZero);
                for (unsigned n = 0; n < 31; ++n) c.x[n] = 0xDEAD000000000000ull | n;
                c.x[0] = 0x1000, c.x[1] = 0x1800, c.x[2] = 0x30, c.x[31] = 0x2EE0;
                for (unsigned n = 0; n < 32; ++n) c.v[n].d[0] = 0x5555000000000000ull | n, c.v[n].d[1] = 0xAAAA000000000000ull | n;
                break;
            case SNX_A64P_OP_MARK: want = c; memcpy(want_mem.data(), g_mem, kWindow); break;
            case SNX_A64P_OP_WANT_X: want.x[op->reg] = op->a; break;
            case SNX_A64P_OP_WANT_V: want.v[op->reg].d[0] = op->a; want.v[op->reg].d[1] = op->b; break;
            case SNX_A64P_OP_WANT_MEM: memcpy(&want_mem[op->a - g_base], &op->b, op->reg); break;
            case SNX_A64P_OP_SAME:
                for (unsigned n = 0; n < 32; ++n) {
                    snprintf(what, sizeof what, "X%u", n);
                    expect(c.x[n] == want.x[n], what, c.x[n], want.x[n]);
                    snprintf(what, sizeof what, "V%u", n);
                    expect(!memcmp(&c.v[n], &want.v[n], 16), what, c.v[n].d[0], want.v[n].d[0]);
                }
                for (uint64_t n = 0; n < kWindow; ++n)
                    if (g_mem[n] != want_mem[n]) {
                        snprintf(what, sizeof what, "the byte at %llx", static_cast<unsigned long long>(g_base + n));
                        expect(false, what, g_mem[n], want_mem[n]);
                        break;
                    }
                break;
            default: expect(false, "an unknown step of the script", op->op, 0);
        }
    }
    return cases;
}

static bool is_nan(uint32_t v) { return (v & 0x7F800000u) == 0x7F800000u && (v & 0x007FFFFFu); }

static void minmax() {
    size_t w = 0;
    for (const SnxA64pMinMaxWord& word : snx_a64p_minmax_words) {
        for (const uint32_t fpcr : {0u, kFz, kDn, kFz | kDn})
            for (const SnxA64pMinMax& row : snx_a64p_minmax)
                for (int swap = 0; swap < (row.one_way ? 1 : 2); ++swap) {
                    const uint32_t raw = row.result[word.column], want = (fpcr & kDn) && is_nan(raw) ? 0x7FC00000u : raw;
                    Ctx c = fresh();
                    nx_set_fpcr(&c, fpcr);
                    c.v[0].d[0] = 42;
                    c.v[1].d[0] = swap ? row.b : row.a;
                    c.v[2].d[0] = swap ? row.a : row.b;
                    g_minmax_steps[w](&c);
                    static char what[96];
                    snprintf(what, sizeof what, fpcr & kDn && raw != want ? "a NaN under FPCR.DN" : "minimum / maximum of %08x, %08x", c.v[1].w[0], c.v[2].w[0]);
                    g_name = word.text;
                    expect(c.v[0].d[0] == want, what, c.v[0].d[0], want);
                }
        ++w;
    }
}

static void fixed() {
    size_t i = 0;
    for (const SnxA64pFixed& f : snx_a64p_fixed) {
        Ctx c = fresh();
        c.v[0].d[0] = f.input;
        g_fixed_steps[i++](&c);
        char what[96];
        snprintf(what, sizeof what, "%016llx to %d bits, rounding %d", f.input, f.int_width, f.rm);
        g_name = "FPToFixed";
        expect(c.x[0] == f.output, what, c.x[0], f.output);
        if (f.fpsr != ~0u) expect(nx_get_fpsr(&c) == f.fpsr, "FPSR", nx_get_fpsr(&c), f.fpsr);
    }
}

int main() {
    const int cases = script();
    minmax();
    fixed();
    for (size_t i = 0; i < sizeof kGaps / sizeof kGaps[0]; i++)
        if (!g_gap_seen[i]) {
            printf("FAIL %s: %s is right now: take it off a64_gaps.inc\n", kGaps[i].first, kGaps[i].second);
            ++g_failures;
        }
    printf("%d cases, %d checks: %d failed, %d known gaps\n", cases, g_checks, g_failures, g_gaps);
    return g_failures != 0;
}
