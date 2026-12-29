// SPDX-License-Identifier: GPL-3.0-or-later
// The kernel calls the test programs use, straight from Horizon's own interface: https://switchbrew.org/wiki/SVC
#pragma once
typedef unsigned int u32;
typedef unsigned long long u64;
typedef u32 Handle;
#define EXPORT __attribute__((visibility("default")))        // other modules may use it, or this one takes it from another
#define HZ_CALL static inline __attribute__((always_inline))
#define HZ_CLOBBER "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "cc", "memory"

HZ_CALL u32 svc_set_heap_size(void** out, u64 size) {
    register u64 x0 __asm__("x0"), x1 __asm__("x1") = size;
    __asm__ volatile("svc #0x01" : "=r"(x0), "+r"(x1) : : "x2", HZ_CLOBBER);
    *out = (void*)x1;
    return (u32)x0;
}
HZ_CALL u32 svc_set_memory_permission(u64 at, u64 size, u32 permission) {
    register u64 x0 __asm__("x0") = at, x1 __asm__("x1") = size, x2 __asm__("x2") = permission;
    __asm__ volatile("svc #0x02" : "+r"(x0), "+r"(x1), "+r"(x2) : : HZ_CLOBBER);
    return (u32)x0;
}
typedef struct { u64 at, size; u32 state, attribute, permission, ipc_refs, device_refs, padding; } MemoryInfo;
HZ_CALL u32 svc_query_memory(MemoryInfo* out, u64 at) {
    register u64 x0 __asm__("x0") = (u64)out, x1 __asm__("x1"), x2 __asm__("x2") = at;
    __asm__ volatile("svc #0x06" : "+r"(x0), "=r"(x1), "+r"(x2) : : HZ_CLOBBER);
    return (u32)x0;
}
HZ_CALL u32 svc_create_thread(Handle* out, void (*entry)(void*), void* arg, void* stack_top, int priority, int core) {
    register u64 x0 __asm__("x0"), x1 __asm__("x1") = (u64)entry, x2 __asm__("x2") = (u64)arg, x3 __asm__("x3") = (u64)stack_top;
    register u64 x4 __asm__("x4") = (u64)(long long)priority, x5 __asm__("x5") = (u64)(long long)core;
    __asm__ volatile("svc #0x08" : "=r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5)
                     : : "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "cc", "memory");
    *out = (Handle)x1;
    return (u32)x0;
}
HZ_CALL u32 svc_start_thread(Handle h) {
    register u64 x0 __asm__("x0") = h;
    __asm__ volatile("svc #0x09" : "+r"(x0) : : "x1", "x2", HZ_CLOBBER);
    return (u32)x0;
}
HZ_CALL void svc_exit_thread(void) { __asm__ volatile("svc #0x0a" : : : "x0", "x1", "x2", HZ_CLOBBER); }
HZ_CALL void svc_sleep_thread(long long ns) {
    register u64 x0 __asm__("x0") = (u64)ns;
    __asm__ volatile("svc #0x0b" : "+r"(x0) : : "x1", "x2", HZ_CLOBBER);
}
HZ_CALL u32 svc_close_handle(Handle h) {
    register u64 x0 __asm__("x0") = h;
    __asm__ volatile("svc #0x16" : "+r"(x0) : : "x1", "x2", HZ_CLOBBER);
    return (u32)x0;
}
HZ_CALL u32 svc_wait_one(Handle h, long long timeout_ns) {
    register u64 x0 __asm__("x0"), x1 __asm__("x1") = (u64)&h, x2 __asm__("x2") = 1, x3 __asm__("x3") = (u64)timeout_ns;
    __asm__ volatile("svc #0x18" : "=r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
                     : : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "cc", "memory");
    return (u32)x0;
}
HZ_CALL u32 svc_connect_to_named_port(Handle* out, const char* name) {
    register u64 x0 __asm__("x0"), x1 __asm__("x1") = (u64)name;
    __asm__ volatile("svc #0x1f" : "=r"(x0), "+r"(x1) : : "x2", HZ_CLOBBER);
    *out = (Handle)x1;
    return (u32)x0;
}
HZ_CALL u32 svc_send_sync_request(Handle session) {
    register u64 x0 __asm__("x0") = session;
    __asm__ volatile("svc #0x21" : "+r"(x0) : : "x1", "x2", HZ_CLOBBER);
    return (u32)x0;
}
HZ_CALL void svc_print(const char* text, u64 length) {
    register u64 x0 __asm__("x0") = (u64)text, x1 __asm__("x1") = length;
    __asm__ volatile("svc #0x27" : "+r"(x0), "+r"(x1) : : "x2", HZ_CLOBBER);
}
