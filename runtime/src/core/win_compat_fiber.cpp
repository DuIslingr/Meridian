// SPDX-License-Identifier: GPL-3.0-or-later
// win_compat fibers: the Windows fiber API on top of ucontext (core/fiber_hle.cpp drives it for nn::os fibers).
// Semantics that matter to the consumer:
//  - ConvertThreadToFiber saves the running thread's context; a later SwitchToFiber back to it resumes inside the
//    SwitchToFiber call that last left it, exactly like Windows.
//  - SwitchToFiber(same fiber) is a no-op (fiber_hle's exit path spins on it; we yield so the spin is not hot).
//  - When a fiber routine returns the fiber is dead; switching to a dead fiber does nothing, like the Windows behaviour
//    of "the fiber terminated" (the game's own bookkeeping returns to the caller before that can matter).
//  - Fiber handles are only touched from the owning host thread; Windows enforces the same rule.
#if !defined(_WIN32)
#include "nxrt/win_compat.h"

#include "win_compat_internal.h"

#include <cstdlib>
#include <mutex>
#include <utility>
#include <vector>
#include <ucontext.h>

#include <sched.h>
#include <sys/mman.h>
#include <unistd.h>

using namespace wc;

namespace {

constexpr SIZE_T kDefaultFiberStack = 64ull << 20;  // CreateFiber(0): what the game programs reserve on Windows (cmake/NxrtGame.cmake)

struct FiberObj {
    ucontext_t ctx {};
    void* stack = nullptr;          // owned mapping, a guard page first; null for the thread root (a converted thread)
    SIZE_T stack_size = 0;          // without the guard page
    void* param = nullptr;          // GetFiberData
    PFIBER_START_ROUTINE fn = nullptr;
    bool root = false;              // a converted host thread, never freed while the thread lives
    bool started = false;
    bool dead = false;
};

constexpr SIZE_T kGuard = 4096;

// Translated code needs far more stack than the console's fibers did, and running off the end has to be a fault, not a write into somebody
// else's memory. Only the pages used cost memory.
// A stack that is done waits for the next fiber (up to kSpareStacks of the default size): mapping takes the address space's lock, which every
// thread that maps or protects memory waits for; ssbu-recomp's fork hype-bros (84e6c0d4) measured an unmap of 108 ms in a fight.
constexpr size_t kSpareStacks = 64;
constexpr SIZE_T kKeepTouched = 256 * 1024;     // at the top of a waiting stack; the rest goes back to the system when it needs memory
std::mutex g_spare_mu;
std::vector<void*> g_spare;

void* map_stack(SIZE_T size) {
    if (size == kDefaultFiberStack) {
        std::lock_guard<std::mutex> lk(g_spare_mu);
        if (!g_spare.empty()) {
            void* m = g_spare.back();
            g_spare.pop_back();
            return m;
        }
    }
    void* m = mmap(nullptr, kGuard + size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
    if (m == MAP_FAILED) return nullptr;
    mprotect(m, kGuard, PROT_NONE);
    return m;
}
void free_stack(FiberObj* f) {
    void* const m = std::exchange(f->stack, nullptr);
    if (!m) return;
    if (f->stack_size == kDefaultFiberStack) {
        madvise(static_cast<char*>(m) + kGuard, f->stack_size - kKeepTouched, MADV_FREE);
        std::lock_guard<std::mutex> lk(g_spare_mu);
        if (g_spare.size() < kSpareStacks) { g_spare.push_back(m); return; }
    }
    munmap(m, kGuard + f->stack_size);
}

thread_local FiberObj* t_current = nullptr;   // the fiber running on this host thread (nullptr: not fiber-aware yet)
thread_local FiberObj* t_root = nullptr;      // the thread's root fiber (SwitchToFiber(nullptr) target)

void fiber_start(FiberObj* f) {
    f->started = true;
    f->fn(f->param);
    // Windows: returning from the fiber routine terminates the fiber. fiber_hle switches away itself before its entry
    // returns; if a raw fiber routine returns anyway, park the fiber so its stack stays valid until DeleteFiber.
    f->dead = true;
    for (;;) sched_yield();
}

// makecontext passes int arguments; hand the object pointer over as its low and high halves (the classic idiom:
// TLS would break when several fibers are created before the first switch).
void fiber_thunk(unsigned lo, unsigned hi) {
    const uintptr_t p = (uintptr_t)lo | ((uintptr_t)hi << 32);
    fiber_start(reinterpret_cast<FiberObj*>(p));
}

}  // namespace

// ============================================================================
// conversion and creation
// ============================================================================
HANDLE ConvertThreadToFiberEx(void*, DWORD flags) {
    if (t_root) {
        set_errno_win(ERROR_ALREADY_INITIALIZED);   // one fiber per thread: Windows reports this too
        return nullptr;
    }
    auto* f = new FiberObj();
    f->root = true;
    f->started = true;
    f->param = nullptr;
    (void)flags;   // FIBER_FLAG_FLOAT_SWITCH: ucontext always carries the FP/VECTOR state
    if (getcontext(&f->ctx) != 0) return nullptr;   // never in practice
    t_current = f;
    t_root = f;
    set_errno_win(ERROR_SUCCESS);
    return Tag(f, kHdFiber);
}

HANDLE ConvertThreadToFiber(void* param) {
    HANDLE h = ConvertThreadToFiberEx(param, 0);
    if (h) Untag<FiberObj>(h, kHdFiber)->param = param;
    return h;
}

HANDLE CreateFiberEx(SIZE_T stack_commit, SIZE_T stack_reserve, DWORD flags, PFIBER_START_ROUTINE fn, void* arg) {
    if (!fn) { set_errno_win(ERROR_INVALID_PARAMETER); return nullptr; }
    SIZE_T size = stack_reserve ? stack_reserve : stack_commit ? stack_commit : kDefaultFiberStack;
    if (size < 64 * 1024) size = 64 * 1024;
    if (size > PTRDIFF_MAX) { set_errno_win(ERROR_NOT_ENOUGH_MEMORY); return nullptr; }      // rounding it up would wrap
    auto* f = new FiberObj();
    size = (size + kGuard - 1) & ~static_cast<SIZE_T>(kGuard - 1);
    f->stack = map_stack(size);
    if (!f->stack) { delete f; set_errno_win(ERROR_NOT_ENOUGH_MEMORY); return nullptr; }
    f->stack_size = size;
    f->param = arg;
    f->fn = fn;
    (void)flags;
    getcontext(&f->ctx);
    f->ctx.uc_stack.ss_sp = static_cast<char*>(f->stack) + kGuard;
    f->ctx.uc_stack.ss_size = size;
    f->ctx.uc_link = nullptr;   // the trampoline parks the fiber instead of returning
    const uintptr_t p = reinterpret_cast<uintptr_t>(f);
    makecontext(&f->ctx, (void (*)())fiber_thunk, 2, (unsigned)p, (unsigned)(p >> 32));
    set_errno_win(ERROR_SUCCESS);
    return Tag(f, kHdFiber);
}

HANDLE CreateFiber(SIZE_T stack_size, PFIBER_START_ROUTINE fn, void* arg) {
    return CreateFiberEx(0, stack_size, 0, fn, arg);
}

// ============================================================================
// switching
// ============================================================================
void SwitchToFiber(HANDLE fiber) {
    FiberObj* target = fiber ? Untag<FiberObj>(fiber, kHdFiber) : t_root;   // nullptr: back to the thread root
    if (!target || target->dead) { set_errno_win(ERROR_INVALID_HANDLE); return; }
    if (!t_current) { set_errno_win(ERROR_INVALID_PARAMETER); return; }   // thread was never converted
    if (target == t_current) { sched_yield(); return; }                    // fiber_hle's finished-fiber spin
    FiberObj* from = t_current;
    t_current = target;
    swapcontext(&from->ctx, &target->ctx);
    // resumed: whoever switched to our fiber has left it again
    set_errno_win(ERROR_SUCCESS);
}

void DeleteFiber(HANDLE fiber) {
    FiberObj* f = Untag<FiberObj>(fiber, kHdFiber);
    if (!f || f->root || f == t_current) { set_errno_win(ERROR_INVALID_PARAMETER); return; }
    // Only unstarted or parked fibers reach here (FinalizeFiber checks started itself); the parked trampoline never
    // touches its stack again, so freeing it is safe.
    free_stack(f);
    delete f;
    set_errno_win(ERROR_SUCCESS);
}

HANDLE GetCurrentFiber() {
    return t_current ? Tag(t_current, kHdFiber) : nullptr;
}

HANDLE GetFiberData() {
    return t_current ? t_current->param : nullptr;
}

// The guard page of the running fiber (asked by the fault handler).
bool wc::fiber_guard_hit(uint64_t addr) {
    const FiberObj* f = t_current;
    return f && f->stack && addr - reinterpret_cast<uintptr_t>(f->stack) < kGuard;
}

bool wc::close_fiber_obj(void* h) {
    FiberObj* f = Untag<FiberObj>(h, kHdFiber);
    if (!f) return false;
    if (f == t_current) return false;   // CloseHandle on the running fiber: Windows also fails this
    if (f == t_root) return false;      // the root keeps the thread's context; it dies with the thread
    free_stack(f);
    delete f;
    return true;
}

#endif  // !_WIN32
