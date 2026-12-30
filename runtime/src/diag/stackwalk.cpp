// SPDX-License-Identifier: GPL-3.0-or-later
// Pattern from smo-recomp runtime/core/hostrt.c crash_filter (RtlVirtualUnwind loop).
#include "stackwalk.h"

namespace nxrt::detail {

namespace {

#ifdef _WIN32
bool stack_readable(DWORD64 addr, size_t bytes) {
    if (addr < 0x10000 || (addr & 7) != 0) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<LPCVOID>(static_cast<uintptr_t>(addr)), &mbi, sizeof mbi)) return false;
    if (mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    const DWORD kReadable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                            PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!(mbi.Protect & kReadable)) return false;
    const DWORD64 region_end = static_cast<DWORD64>(reinterpret_cast<uintptr_t>(mbi.BaseAddress)) + mbi.RegionSize;
    return addr + bytes <= region_end;
}
#else
// Reads two stack words through the kernel (process_vm_readv): a bad address is an error, not a fault, and no lock is taken. The
// walked thread may be paused inside VirtualAlloc with the shim's region table locked; VirtualQuery waits for that lock, so asking it
// here hung the sampler and, with it, the paused thread for good.
bool read_pair(DWORD64 addr, uint64_t (&out)[2]) {
    if (addr < 0x10000 || (addr & 7) != 0) return false;
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(static_cast<uintptr_t>(addr)), out, sizeof out, &got) &&
           got == sizeof out;
}
#endif

}  // namespace

size_t capture_stack(const CONTEXT* ctx, uint64_t* frames, size_t max) {
    if (!ctx || !frames || max == 0) return 0;
    CONTEXT c = *ctx;
    size_t n = 0;
#ifdef _WIN32
    __try {
        while (n < max && c.Rip) {
            frames[n++] = c.Rip;
            DWORD64 image_base = 0;
            RUNTIME_FUNCTION* rf = RtlLookupFunctionEntry(c.Rip, &image_base, nullptr);
            if (!rf) {  // leaf function without unwind info: the return address is at [rsp]
                if (!stack_readable(c.Rsp, sizeof(DWORD64))) break;
                c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
                c.Rsp += 8;
                if (n > 1) break;   // only the first frame may be a leaf; anything else means we lost the chain
                continue;
            }
            if (!stack_readable(c.Rsp, 64)) break;
            void* handler_data = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, c.Rip, rf, &c, &handler_data, &establisher, nullptr);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // Under Wine/Proton, unwinding a thread suspended inside a unix-call transition can fault in ntdll!RtlVirtualUnwind.
    }
#else
    // Linux: walk the frame-pointer chain (rbp -> {next_rbp, return_address}). Only code built with -fno-omit-frame-pointer has one
    // (the runtime and what is built with it are, translated code too: CMakeLists.txt; system libraries are not); elsewhere rbp holds anything and the walk ends early.
    while (n < max && c.Rip) {
        frames[n++] = c.Rip;
        uint64_t fp[2];
        if (!read_pair(c.Rbp, fp)) break;
        const uint64_t next = fp[0], ret = fp[1];
        if (ret <= 0x10000 || next <= c.Rbp) break;   // corrupted or top-of-stack: stop, keep what we have
        c.Rbp = next;
        c.Rip = ret;
    }
#endif
    return n;
}

}  // namespace nxrt::detail
