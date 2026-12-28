// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_guest_read.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <pthread.h>
#include "nxrt/win_compat.h"
#endif

#include "nxrt/gauge.h"
#include "nxrt/log.h"

#ifdef _MSC_VER
#define NXRT_NOINLINE __declspec(noinline)
#else
#define NXRT_NOINLINE __attribute__((noinline))
#endif

namespace nxrt::nvn::be::gpu {
namespace {

constexpr size_t kPage = 4096;
nxrt::GaugeCounter g_gone_reads("nvn.guest_reads_gone");
std::atomic<uint64_t> g_epoch{1};

struct Gone {
    uint64_t epoch = 0;
    std::vector<std::pair<uintptr_t, uintptr_t>> runs;   // [lo, hi) host addresses
};
thread_local Gone tls_gone;

// Functions of their own: a fault inside __try is only sure to be caught in a callee.
NXRT_NOINLINE void copy_raw(void* dst, const void* src, size_t n) { std::memcpy(dst, src, n); }
NXRT_NOINLINE void touch_raw(void*, const void* src, size_t n) {
    const volatile uint8_t* p = static_cast<const volatile uint8_t*>(src);
    for (size_t i = 0; i < n; i += kPage - ((reinterpret_cast<uintptr_t>(src) + i) & (kPage - 1))) (void)p[i];
}
using Raw = void (*)(void*, const void*, size_t);

// fn(dst, src, n), false when it faulted. The runtime's own handlers come first: a page they repair (write tracking, lazily committed heap)
// is no fault here.
bool guarded(Raw fn, void* dst, const void* src, size_t n) {
#ifdef _WIN32
    __try {
        fn(dst, src, n);
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER
                                                                                                                  : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
#else
    // NX_TRY, but without saving the signal mask, which is a system call for every copy. The handler blocks only the signal it runs for.
    NX_TRY_SCOPE scope;
    if (sigsetjmp(scope.frame.buf, 0) == 0) {
        fn(dst, src, n);
        return true;
    }
    sigset_t s;
    sigemptyset(&s);
    sigaddset(&s, SIGSEGV);
    sigaddset(&s, SIGBUS);
    pthread_sigmask(SIG_UNBLOCK, &s, nullptr);
    return false;
#endif
}

// The end of the known gone run that holds `a`, or 0.
uintptr_t gone_until(uintptr_t a) {
    for (const auto& r : tls_gone.runs)
        if (a >= r.first && a < r.second) return r.second;
    return 0;
}
bool gone_in(uintptr_t a, uintptr_t end) {
    if (tls_gone.runs.empty()) return false;
    if (tls_gone.epoch != g_epoch.load(std::memory_order_relaxed)) {
        tls_gone.runs.clear();
        return false;
    }
    return std::any_of(tls_gone.runs.begin(), tls_gone.runs.end(), [&](const auto& r) { return r.first < end && a < r.second; });
}
// The access at page `a` faulted: the run of pages that are gone with it, as far as `end`.
uintptr_t note_gone(uintptr_t a, uintptr_t end) {
    uintptr_t to = a + kPage;
    MEMORY_BASIC_INFORMATION mi{};
    if (VirtualQuery(reinterpret_cast<const void*>(a), &mi, sizeof mi) == sizeof mi && mi.State != MEM_COMMIT)
        to = std::max<uintptr_t>(to, std::min<uintptr_t>((end + kPage - 1) & ~uintptr_t{kPage - 1}, reinterpret_cast<uintptr_t>(mi.BaseAddress) + mi.RegionSize));
    const uint64_t now = g_epoch.load(std::memory_order_relaxed);
    if (tls_gone.epoch != now) {
        tls_gone.runs.clear();
        tls_gone.epoch = now;
    }
    if (tls_gone.runs.size() < 64) tls_gone.runs.push_back({a, to});
    return to;
}
void count(const void* at) {
    g_gone_reads.add(1);
    static std::atomic<int> told{0};
    if (told.load(std::memory_order_relaxed) < 3 && told.fetch_add(1) < 3)
        NXLOG_I("nvn.pool", "a GPU binding reaches memory the game has given back (near %p): it reads as zeros", at);
}

// Page by page where the whole did not go. zero: a missing page becomes zeros in dst.
bool by_pages(Raw fn, uint8_t* dst, const uint8_t* src, size_t n, uintptr_t guest, bool zero) {
    bool all = true;
    for (size_t at = 0; at < n;) {
        const uintptr_t a = guest + at, page = a & ~uintptr_t{kPage - 1};
        size_t len = std::min<size_t>(n - at, page + kPage - a);
        uintptr_t gone = gone_until(a);
        if (!gone && !guarded(fn, dst + at, src + at, len)) gone = note_gone(page, guest + n);
        if (gone) {
            all = false;
            len = std::min<size_t>(n - at, gone - a);
            if (zero) std::memset(dst + at, 0, len);
        }
        at += len;
    }
    if (!all) count(reinterpret_cast<const void*>(guest));
    return all;
}

}  // namespace

bool guest_read(void* dst, const void* src, size_t n) {
    if (!n) return true;
    const uintptr_t a = reinterpret_cast<uintptr_t>(src);
    if (!gone_in(a, a + n) && guarded(copy_raw, dst, src, n)) return true;
    return by_pages(copy_raw, static_cast<uint8_t*>(dst), static_cast<const uint8_t*>(src), n, a, true);
}

bool guest_write(void* dst, const void* src, size_t n) {
    if (!n) return true;
    const uintptr_t a = reinterpret_cast<uintptr_t>(dst);
    if (!gone_in(a, a + n) && guarded(copy_raw, dst, src, n)) return true;
    return by_pages(copy_raw, static_cast<uint8_t*>(dst), static_cast<const uint8_t*>(src), n, a, false);
}

bool guest_there(const void* p, size_t n) {
    if (!n) return true;
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    if (gone_in(a, a + n)) return false;
    if (guarded(touch_raw, nullptr, p, n)) return true;
    count(p);
    return false;
}

void guest_read_next_submission() { g_epoch.fetch_add(1, std::memory_order_relaxed); }
uint64_t guest_gone_reads() { return static_cast<uint64_t>(g_gone_reads.get()); }

}  // namespace nxrt::nvn::be::gpu
