// SPDX-License-Identifier: GPL-3.0-or-later
// Requests to a service, as a Switch 1 program sends them: https://switchbrew.org/wiki/IPC_Marshalling
#pragma once
#include "horizon.h"

// Sends command `id` with `n` numbers (and with the process id in front, when `pid` is set, and a handle). The answer's first number goes to *out
// and its handle to *out_handle, when they are not null. Returns the service's result.
static u32 ipc_call(Handle session, u32 id, int pid, Handle copy, const u64* args, int n, u64* out, Handle* out_handle) {
    volatile u32* m;
    __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(m));
    int at = 0;
    m[at++] = 4;                                              // a request
    const int size_word = at++;
    if (pid || copy) {
        m[at++] = (pid ? 1u : 0u) | (copy ? 2u : 0u);
        if (pid) { m[at++] = 0; m[at++] = 0; }
        if (copy) m[at++] = copy;
    }
    while (at & 3) m[at++] = 0;
    m[at++] = 0x49434653;                                     // SFCI
    m[at++] = 0;
    m[at++] = id;
    m[at++] = 0;
    for (int i = 0; i < n; i++) {
        m[at++] = (u32)args[i];
        m[at++] = (u32)(args[i] >> 32);
    }
    m[size_word] = (4u + 4u + 2u * (u32)n) | (pid || copy ? 0x80000000u : 0);
    const u32 rc = svc_send_sync_request(session);
    if (rc) return rc;
    at = 2;
    u32 handle = 0;
    if (m[1] & 0x80000000u) {
        const u32 what = m[at++];
        if (what & 1) at += 2;
        if ((what >> 1 & 15) + (what >> 5 & 15)) handle = m[at];
        at += (int)((what >> 1 & 15) + (what >> 5 & 15));
    }
    while (at & 3) at++;
    if (m[at] != 0x4F434653) return ~0u;                      // SFCO
    if (out) *out = m[at + 4] | (u64)m[at + 5] << 32;
    if (out_handle) *out_handle = handle;
    return m[at + 2];
}

// The service `name` (at most eight characters).
static u32 ipc_service(Handle* out, const char* name) {
    Handle sm;
    u32 rc = svc_connect_to_named_port(&sm, "sm:");
    if (rc) return rc;
    u64 word = 0;
    if ((rc = ipc_call(sm, 0, 1, 0, &word, 1, 0, 0))) return rc;
    for (int i = 0; i < 8 && name[i]; i++) word |= (u64)(unsigned char)name[i] << (8 * i);
    rc = ipc_call(sm, 1, 0, 0, &word, 1, 0, out);
    svc_close_handle(sm);
    return rc;
}
