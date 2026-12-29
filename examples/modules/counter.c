// SPDX-License-Identifier: GPL-3.0-or-later
// A module program.c loads: data of its own, a constructor, and a call into the program.
#include "horizon.h"

EXPORT void note(int value);             // program.c

static int g_step = 5;                   // .data
static int g_calls;                      // .bss
static int g_start;

__attribute__((constructor)) static void begin(void) { g_start = 100; }

// 100 + 5 * (how often it was called since the module was loaded) + x
EXPORT int count(int x) {
    const int value = g_start + g_step * __atomic_add_fetch(&g_calls, 1, __ATOMIC_SEQ_CST) + x;
    note(value);
    return value;
}
EXPORT int steady(int x) { return g_step * x; }
