// SPDX-License-Identifier: GPL-3.0-or-later
// The smallest "game": a Horizon program of our own. It takes memory from the kernel, lets a second thread add numbers in it, and says so.
// examples/hello builds it into a Switch module, recompiles that like a game's and runs it on the runtime.
#include "horizon.h"

static u64 g_total;                     // .bss
static const u64 g_first = 1;           // .rodata
static u64 g_last = 100;                // .data

static void add_up(void* arg) {
    u64* values = (u64*)arg;
    for (u64 i = g_first; i <= g_last; i++) values[i] = i;
    for (u64 i = g_first; i <= g_last; i++) __atomic_fetch_add(&g_total, values[i], __ATOMIC_SEQ_CST);
    svc_exit_thread();
}

static void say(const char* text) {
    u64 n = 0;
    while (text[n]) n++;
    svc_print(text, n);
}

// x1 is the main thread's handle; the result is the process's exit code: 0, or the step that failed.
int program_main(void* exception_info, Handle main_thread) {
    if (exception_info || !main_thread) return 1;
    void* heap = 0;
    if (svc_set_heap_size(&heap, 0x200000) || !heap) return 2;
    Handle thread;
    char* stack_top = (char*)heap + 0x200000;
    if (svc_create_thread(&thread, add_up, heap, stack_top, 44, -2)) return 3;
    if (svc_start_thread(thread)) return 4;
    if (svc_wait_one(thread, 5000000000ll)) return 5;
    svc_close_handle(thread);
    if (g_total != 5050) return 6;
    say("Hello from a recompiled program: 1 + 2 + ... + 100 = 5050");
    return 0;
}
