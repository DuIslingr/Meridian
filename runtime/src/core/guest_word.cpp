// SPDX-License-Identifier: GPL-3.0-or-later
#include "guest_word.h"

#ifdef _WIN32
#include <windows.h>

#include <intrin.h>
#else
#include "win_compat_internal.h"
#endif

namespace nxrt::guest_word {

#ifdef _WIN32

// Clang's __try catches a fault only in a function that is called from it, not in its own body: each access is a function that stays one.
namespace {
__declspec(noinline) uint32_t read32(uint64_t addr) { return *reinterpret_cast<volatile uint32_t*>(addr); }
__declspec(noinline) uint64_t read64(uint64_t addr) { return *reinterpret_cast<volatile uint64_t*>(addr); }
__declspec(noinline) void write32(uint64_t addr, uint32_t v) { InterlockedExchange(reinterpret_cast<volatile LONG*>(addr), static_cast<LONG>(v)); }
__declspec(noinline) uint32_t swap32(uint64_t addr, uint32_t expected, uint32_t v) {
    return static_cast<uint32_t>(InterlockedCompareExchange(reinterpret_cast<volatile LONG*>(addr), static_cast<LONG>(v), static_cast<LONG>(expected)));
}
}  // namespace

#define NX_GUARDED(...) \
    __try { __VA_ARGS__ } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {}

__declspec(noinline) bool load32(uint64_t addr, uint32_t* out) {
    NX_GUARDED(*out = read32(addr); return true;)
    return false;
}
__declspec(noinline) bool load64(uint64_t addr, uint64_t* out) {
    NX_GUARDED(*out = read64(addr); return true;)
    return false;
}
__declspec(noinline) bool store32(uint64_t addr, uint32_t v) {
    NX_GUARDED(write32(addr, v); return true;)
    return false;
}
__declspec(noinline) Cas cas32(uint64_t addr, uint32_t expected, uint32_t v) {
    NX_GUARDED(return swap32(addr, expected, v) == expected ? Cas::Done : Cas::Other;)
    return Cas::Gone;
}

#else

namespace {
struct Fixup {
    uint64_t at, to;
};
// The fault handler has to be there before the first fault, also in a program that has not set up the guest's memory yet.
void handler_ready() {
    static const bool once = (wc::install_signals_for_thread_pub(), true);
    (void)once;
}
}  // namespace
extern "C" {
extern const Fixup __start_nx_fixup[] __attribute__((visibility("hidden")));
extern const Fixup __stop_nx_fixup[] __attribute__((visibility("hidden")));
}

// The instruction at 1; a fault there goes on at 3, which sets `gone` and jumps behind it.
#define NX_GUARDED(insn)                                    \
    "1: " insn "\n2:\n"                                     \
    ".pushsection .text.nx_fixup, \"ax\", @progbits\n"      \
    "3: movl $1, %k[gone]\n   jmp 2b\n"                     \
    ".popsection\n"                                         \
    ".pushsection nx_fixup, \"aw\", @progbits\n"            \
    ".balign 8\n   .quad 1b, 3b\n"                          \
    ".popsection\n"

bool load32(uint64_t addr, uint32_t* out) {
    handler_ready();
    uint32_t v = 0, gone = 0;
    asm volatile(NX_GUARDED("movl (%[a]), %[v]") : [v] "+r"(v), [gone] "+r"(gone) : [a] "r"(addr) : "memory");
    if (gone) return false;
    *out = v;
    return true;
}
bool load64(uint64_t addr, uint64_t* out) {
    handler_ready();
    uint64_t v = 0;
    uint32_t gone = 0;
    asm volatile(NX_GUARDED("movq (%[a]), %[v]") : [v] "+r"(v), [gone] "+r"(gone) : [a] "r"(addr) : "memory");
    if (gone) return false;
    *out = v;
    return true;
}
bool store32(uint64_t addr, uint32_t v) {
    handler_ready();
    uint32_t gone = 0;
    asm volatile(NX_GUARDED("xchgl %[v], (%[a])") : [v] "+r"(v), [gone] "+r"(gone) : [a] "r"(addr) : "memory");
    return !gone;
}
Cas cas32(uint64_t addr, uint32_t expected, uint32_t v) {
    handler_ready();
    uint32_t gone = 0, seen = expected;
    asm volatile(NX_GUARDED("lock cmpxchgl %[v], (%[a])") : "+a"(seen), [gone] "+r"(gone) : [a] "r"(addr), [v] "r"(v) : "memory", "cc");
    return gone ? Cas::Gone : seen == expected ? Cas::Done : Cas::Other;
}

uint64_t resume_at(uint64_t rip) {
    for (const Fixup* f = __start_nx_fixup; f != __stop_nx_fixup; ++f)
        if (f->at == rip) return f->to;
    return 0;
}

#endif

}  // namespace nxrt::guest_word
