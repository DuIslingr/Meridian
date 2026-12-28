// SPDX-License-Identifier: GPL-3.0-or-later
// Lifted loops that wait for a word another thread writes (wait_programs.py): each must still wait, and end once the word is written.
#include "nxrecomp/cxx.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

static int g_failures;
extern "C" {
uint64_t nx_ex_gen[NX_EX_SLOTS];
void call_indirect(Ctx*, uint64_t) { ++g_failures; }
void host_import(Ctx*, uint32_t) {}
void guest_trap(const char* what, uint64_t) { std::printf("trap: %s\n", what); ++g_failures; }
void guest_unimpl(uint64_t, uint32_t insn, const char*) { std::printf("not translated: %08x\n", insn); ++g_failures; }
void guest_svc(Ctx*, uint32_t) {}
uint64_t guest_mrs(Ctx*, uint32_t) { return 0; }
void guest_msr(Ctx*, uint32_t, uint64_t) {}
void stx_diag(Ctx*, uint64_t, uint64_t, uint64_t, uint64_t, int) {}
}

#include "wait_programs.inc"

int main() {
    using namespace std::chrono_literals;
    for (const auto& w : kWaits) {
        alignas(16) static uint32_t word[4];
        static uint32_t* pointer[2] = {word, word};
        std::atomic_ref<uint32_t> flag(word[0]);
        flag = 0;
        std::atomic<int> state{0};
        std::thread guest([&] {
            Ctx c{};
            c.x[1] = reinterpret_cast<uint64_t>(word);
            c.x[2] = reinterpret_cast<uint64_t>(pointer);
            state = 1;
            w.run(&c);
            state = (c.x[0] & 1) ? 2 : 3;
        });
        while (state == 0) std::this_thread::yield();
        std::this_thread::sleep_for(30ms);
        if (state != 1) std::printf("FAIL %s: did not wait\n", w.name), ++g_failures;
        flag = 1;
        for (int i = 0; i < 500 && state == 1; i++) std::this_thread::sleep_for(10ms);
        if (state == 1) {
            std::printf("FAIL %s: never saw the word change\n", w.name);
            std::fflush(stdout);
            std::_Exit(1);
        }
        if (state != 2) std::printf("FAIL %s: left without the value\n", w.name), ++g_failures;
        guest.join();
    }
    std::printf("%zu waits, %d failed\n", sizeof kWaits / sizeof kWaits[0], g_failures);
    return g_failures != 0;
}
