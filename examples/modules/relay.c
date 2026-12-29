// SPDX-License-Identifier: GPL-3.0-or-later
// A second module, which uses the first.
#include "horizon.h"

EXPORT int count(int x);                 // counter.c

static char g_big[0x3000];               // more .bss than fits behind the data

EXPORT int relay(int x) {
    for (unsigned i = 0; i < sizeof g_big; i += 64) {
        if (g_big[i]) return -1;         // a module that comes back starts with zeros again
        g_big[i] = 1;
    }
    return 1000 + count(x);
}
