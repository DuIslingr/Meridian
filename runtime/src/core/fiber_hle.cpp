// SPDX-License-Identifier: GPL-3.0-or-later
// nn::os fibers on the host: Monolith's job system runs its workers as cooperative fibers, and the SDK's own
// context switch (nn::os::detail::DispatchFiberContext) saves and restores the guest stack and registers inside guest
// code, which a statically recompiled function cannot do (the restored x30 would return into lifted C++ frames).
//
// So the four fiber entry points are replaced by host implementations on Windows fibers (ConvertThreadToFiber /
// CreateFiber / SwitchToFiber). Each guest FiberType* owns one host fiber with its own stack and its own register set: the
// lifted frames on that stack hold a pointer to it, so it goes with the fiber to whichever thread resumes it. Only the thread
// pointers (TPIDR, TPIDRRO) belong to the thread and are set at every switch. The guest's own stack buffer is used as the SP of
// the fiber function (the game passes it to InitializeFiber), so guest pushes and calls behave as they would on the console.
// Registers per fiber after Duck912/kar-ns2-recomp dbfed221c (GPL-3.0; Kirby Air Riders resumes its job fibers on any worker).
#include "nxrt/abi.h"
#include "nxrt/diag.h"
#include "nxrt/dispatch.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include "fp_mode.h"
#include "../eh/eh_internal.h"

#ifdef _WIN32
#include <windows.h>
#else
#include "nxrt/win_compat.h"
#endif

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace nxrt {
void hle_mark_fiber_switch(HleFn fn);   // dispatch.cpp

// mrs xA, tpidrro_el0; ldr xA, [xA, #0x1f8]; ldr x0, [xA, #n]; ret: n, 0 for other code.
uint32_t fiber_record_offset(const uint32_t code[4]) {
    const uint32_t a = code[0] & 31;
    if ((code[0] & ~31u) != 0xD53BD060 || code[1] != (0xF940FC00u | a << 5 | a) || (code[2] & 0xFFC003FF) != (0xF9400000u | a << 5) || code[3] != 0xD65F03C0) return 0;
    return ((code[2] >> 10) & 0xFFF) * 8;
}

namespace {

using FiberStart = void* (*)(void*);

struct HostFiber {
    void* win = nullptr;      // the Windows fiber
    uint64_t guest = 0;       // the guest FiberType* this fiber answers to
    uint64_t fn = 0;          // guest entry (InitializeFiber's function pointer)
    uint64_t arg = 0;
    uint64_t stack_top = 0;   // guest stack the entry runs on
    Ctx own{};                // the registers of a fiber made by InitializeFiber
    Ctx* ctx = &own;          // the registers this fiber runs on (a thread's first fiber: the thread's own)
    HostFiber* caller = nullptr;   // fiber that switched here (returned to when the entry ends)
    std::atomic<bool> running{false};   // its registers and stack are in use, until the fiber after it has started
    HostFiber* before = nullptr;   // the fiber this one was switched to from
    std::vector<eh::detail::CatchRec*> catches;   // its try blocks while it does not run (then they are the thread's catch_stack)
    bool record = false;      // its FiberType is written along (has_record)
    bool started = false;
    bool done = false;
};

// ---- the SDK's own record ----
// ThreadType (the thread's TLS + 0x1f8) keeps the current fiber, null on the thread's own context, and FiberType its state, entry and stack. A game
// can have GetCurrentFiber built into its own code (Kirby Air Riders), and nn::os::GetCurrentStackInfo goes by it too: with an empty record it
// takes the thread's stack, does not find the stack pointer in it and aborts. The replaced SDK functions tell where the record is.
constexpr uint32_t kKnownCurrent = 0x70;       // sdk 6 to 22: with this place the FiberType fields are the ones below
constexpr uint32_t kUnread = ~0u;
std::atomic<uint32_t> g_current_at{kUnread};   // offset in ThreadType, 0: leave everything alone

uint32_t current_at() {
    uint32_t at = g_current_at.load(std::memory_order_relaxed);
    if (at != kUnread) return at;
    const uint64_t code = module_find_symbol("_ZN2nn2os15GetCurrentFiberEv");
    at = code && mem::is_mapped(code, 16) ? fiber_record_offset(reinterpret_cast<const uint32_t*>(code)) : 0;
    if (code && !at) NXLOG_W("fiber", "this SDK keeps its current fiber somewhere else: its record stays empty");
    g_current_at.store(at, std::memory_order_relaxed);
    return at;
}

// FiberType: +0x20 state (0 none, 1 ready, 2 running), +0x28 entry, +0x30 argument, +0x38 stack, +0x40 the same as mapped, +0x48 its size
bool has_record(uint64_t fiber) { return current_at() == kKnownCurrent && mem::is_mapped(fiber, 0x50); }
void record_state(uint64_t fiber, uint8_t state) { *reinterpret_cast<uint8_t*>(fiber + 0x20) = state; }
// Called at every switch: whether the memory is there is asked once a thread. Out of line, see set_current below.
#if defined(__clang__) || defined(__GNUC__)
__attribute__((noinline))
#else
__declspec(noinline)
#endif
void record_current(const Ctx* c, uint64_t fiber) {
    static thread_local uint64_t t_there = 0;
    if (current_at() != kKnownCurrent) return;
    const uint64_t thread = *reinterpret_cast<const uint64_t*>(c->tpidrro + 0x1F8);
    if (thread != t_there) {
        if (!thread || thread == c->tpidr || !mem::is_mapped(thread, kKnownCurrent + 8)) return;      // no ThreadType there yet (kernel/thread.cpp)
        t_there = thread;
    }
    *reinterpret_cast<uint64_t*>(thread + kKnownCurrent) = fiber;
}

std::mutex g_lock;
std::unordered_map<uint64_t, HostFiber*> g_by_guest;   // guest FiberType* -> host fiber
thread_local HostFiber* t_current = nullptr;           // the fiber running on this host thread
thread_local HostFiber* t_root = nullptr;              // the thread's original fiber (SwitchToFiber(nullptr) target)

// A fiber may be resumed by another thread than the one it left. The compiler does not know that a call can change the thread: it kept the
// address of t_current in a register across the switch, and the thread the fiber had left got the write. A call of its own looks it up again,
// and nothing below reads a thread_local after a switch.
#if defined(__clang__) || defined(__GNUC__)
__attribute__((noinline))
#else
__declspec(noinline)
#endif
void set_current(HostFiber* f) {
    t_current = f;
}

// First thing on a fiber that was switched to: the one before it is saved completely now, another thread may resume it.
void arrived(HostFiber* self) {
    if (self->before) self->before->running.store(false, std::memory_order_release);
    self->before = nullptr;
}

// Leaves `from` for `to` on this thread, and returns when some thread switches back to `from`.
void switch_host(HostFiber* from, HostFiber* to) {
    to->ctx->tpidr = from->ctx->tpidr;         // the thread's, not the fiber's
    to->ctx->tpidrro = from->ctx->tpidrro;
    to->ctx->ex_addr = ~0ull;                  // an exclusive access does not survive a switch
    to->started = true;
    to->running = true;
    to->before = from;
    set_current(to);
    {   // an exception must only find the catch frames that lie on the stack of its own fiber
        std::vector<eh::detail::CatchRec*>& catches = eh::detail::catch_stack();
        from->catches.swap(catches);
        to->catches.swap(catches);
    }
    if (from->record) record_state(from->guest, 1);
    if (to->record) record_state(to->guest, 2);
    record_current(to->ctx, to->ctx == &to->own ? to->guest : 0);
    kernel::set_active_ctx(to->ctx);
    ::SwitchToFiber(to->win);
    arrived(from);
}

HostFiber* find_fiber(uint64_t guest) {
    std::lock_guard<std::mutex> lk(g_lock);
    auto it = g_by_guest.find(guest);
    return it != g_by_guest.end() ? it->second : nullptr;
}

// Forgets a fiber, unless it is running or is a thread's own (freed with the thread). g_lock held; the caller frees what comes back after
// letting go of it (free_fiber): every fiber switch needs the lock.
HostFiber* retire_locked(uint64_t guest) {
    auto it = g_by_guest.find(guest);
    if (it == g_by_guest.end()) return nullptr;
    HostFiber* f = it->second;
    g_by_guest.erase(it);
    for (auto& [g, other] : g_by_guest)
        if (other->caller == f) other->caller = nullptr;
    return f->ctx != &f->own || f->running ? nullptr : f;
}
void free_fiber(HostFiber* f) {
    if (!f) return;
    if (f->win) ::DeleteFiber(f->win);
    delete f;
}

[[noreturn]] void fatal_nowhere(uint64_t guest) {
    NXLOG_E("fiber", "fiber 0x%llx has ended and no fiber is left to go on with", (unsigned long long)guest);
    std::abort();
}

VOID CALLBACK fiber_entry(void* param);

HostFiber* create_host_fiber(HostFiber* self) {
    self->win = ::CreateFiber(0, fiber_entry, self);
    return self;
}

// The thread's current fiber. The first fiber operation of a guest thread converts the host thread into a fiber and
// gives it a guest FiberType* of its own (the game gets it from GetCurrentFiber and switches back to it).
HostFiber* current_or_convert(Ctx* c) {
    if (t_current) return t_current;
    auto* f = new HostFiber();
    f->win = ::ConvertThreadToFiber(nullptr);
    if (!f->win) f->win = ::GetCurrentFiber();
    f->started = true;
    f->running = true;
    f->ctx = c;
    // A fake FiberType object in guest memory, so the pointer the game stores and passes back is a guest address.
    const uint64_t box = mem::alloc_kernel(0x100, 16);
    if (box) {
        *reinterpret_cast<uint64_t*>(static_cast<uintptr_t>(box)) = box;   // self pointer, harmless
        f->guest = box;
    } else {
        f->guest = 0xF1BE000000000000ull | static_cast<uint64_t>(GetCurrentThreadId() & 0xffff);
    }
    {
        std::lock_guard<std::mutex> lk(g_lock);
        g_by_guest[f->guest] = f;
    }
    t_current = f;
    if (!t_root) t_root = f;
    return f;
}

VOID CALLBACK fiber_entry(void* param) {
    auto* f = static_cast<HostFiber*>(param);
    arrived(f);
    crash_guard_stack();
    Ctx* c = f->ctx;
    NXLOG_I("fiber", "fiber 0x%llx starts (entry 0x%llx, arg 0x%llx, sp 0x%llx)", (unsigned long long)f->guest,
            (unsigned long long)f->fn, (unsigned long long)f->arg, (unsigned long long)f->stack_top);
    fp_mode_sync(c, "at the fiber's start", true);
    dispatch_call(c, f->fn);
    // The entry returned: the guest value is the next fiber to switch to (null: back to the caller and finish).
    const uint64_t next = c->x[0];
    f->done = true;
    NXLOG_I("fiber", "fiber 0x%llx returned 0x%llx", (unsigned long long)f->guest, (unsigned long long)next);
    HostFiber* back = f->caller;
    if (HostFiber* tgt = next ? find_fiber(next) : nullptr; tgt && tgt->win && tgt != f) {
        tgt->caller = back;
        switch_host(f, tgt);
    }
    for (;;) {                       // a finished fiber that is resumed again goes back to whoever did it
        if (f->caller) back = f->caller;
        if (!back) fatal_nowhere(f->guest);
        switch_host(f, back);
    }
}

// nn::os::InitializeFiber(FiberType* fiber, FiberType* (*fn)(void*), void* arg, void* stack, size_t size, int prio)
void hle_initialize_fiber(Ctx* c) {
    const uint64_t guest = c->x[0], fn = c->x[1], arg = c->x[2], stack = c->x[3], size = c->x[4];
    auto* f = new HostFiber();
    f->guest = guest;
    f->fn = fn;
    f->arg = arg;
    f->stack_top = (stack + size) & ~static_cast<uint64_t>(15);
    f->own = *c;                       // FPCR comes from the creating thread
    f->own.x[0] = arg;
    f->own.x[29] = 0;
    f->own.x[30] = 0;
    f->own.x[31] = f->stack_top;
    f->own.ex_addr = ~0ull;
    f->own.in_import = nullptr;
    f->record = has_record(guest);
    create_host_fiber(f);
    HostFiber* before = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_lock);
        before = retire_locked(guest);          // initialised again without a FinalizeFiber
        g_by_guest[guest] = f;
    }
    free_fiber(before);
    NXLOG_I("fiber", "InitializeFiber(0x%llx, entry 0x%llx, stack 0x%llx+0x%llx)", (unsigned long long)guest,
            (unsigned long long)fn, (unsigned long long)stack, (unsigned long long)size);
    if (f->record) {
        record_state(guest, 1);
        const uint64_t record[] = {fn, arg, stack, stack, size};
        std::memcpy(reinterpret_cast<void*>(guest + 0x28), record, sizeof record);
    }
    c->x[0] = 0;
}

// nn::os::FinalizeFiber(FiberType* fiber)
void hle_finalize_fiber(Ctx* c) {
    HostFiber* done = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_lock);
        done = retire_locked(c->x[0]);
    }
    free_fiber(done);
    if (has_record(c->x[0])) record_state(c->x[0], 0);
    c->x[0] = 0;
}

// nn::os::SwitchToFiber(FiberType* fiber)
void hle_switch_to_fiber(Ctx* c) {
    HostFiber* cur = current_or_convert(c);
    HostFiber* tgt = c->x[0] ? find_fiber(c->x[0]) : t_root;       // null: back to the thread's root fiber
    if (!tgt) {
        NXLOG_W("fiber", "SwitchToFiber(0x%llx): unknown fiber", (unsigned long long)c->x[0]);
        c->x[0] = 0;
        return;
    }
    c->x[0] = 0;                       // what this call returns, whenever that is
    if (tgt == cur) return;
    // Handed over by a thread that is still on its way out of it: that takes microseconds.
    for (int k = 0; tgt->running.load(std::memory_order_acquire); ++k) {
        if (k == 2000) {
            NXLOG_E("fiber", "SwitchToFiber(0x%llx): it is running on another thread", (unsigned long long)tgt->guest);
            return;
        }
        if (k < 1000) SwitchToThread();
        else Sleep(1);
    }
    tgt->caller = cur;
    NXLOG_D("fiber", "switch 0x%llx -> 0x%llx", (unsigned long long)cur->guest, (unsigned long long)tgt->guest);
    switch_host(cur, tgt);             // back here when a thread resumes this fiber, perhaps another thread than before
    fp_mode_sync(c, "after a fiber switch", true);
}

// nn::os::GetCurrentFiber(): null on the thread's own context, as SwitchToFiber(nullptr) goes back to it
void hle_get_current_fiber(Ctx* c) {
    HostFiber* cur = current_or_convert(c);
    c->x[0] = cur && cur->ctx == &cur->own ? cur->guest : 0;
    static const bool trace = std::getenv("NXRT_FIBER_TRACE") != nullptr;
    if (trace) {
        static std::atomic<unsigned> n{0};
        const unsigned k = ++n;
        if (k <= 20 || (k % 5000) == 0)
            NXLOG_I("fiber", "GetCurrentFiber #%u -> 0x%llx (this fiber 0x%llx)", k, (unsigned long long)c->x[0],
                    (unsigned long long)(cur ? cur->guest : 0));
    }
}

}  // namespace

// The calling guest thread ends: its first fiber goes with it (its registers are the thread's).
void fiber_thread_end() {
    HostFiber* root = t_root;
    if (!root) return;
    std::lock_guard<std::mutex> lk(g_lock);
    g_by_guest.erase(root->guest);
    for (auto& [g, other] : g_by_guest)
        if (other->caller == root) other->caller = nullptr;
}

void fiber_record_use(uint32_t offset) { g_current_at.store(offset, std::memory_order_relaxed); }   // the tests have no sdk

void install_fiber_hle() {
    g_current_at.store(kUnread, std::memory_order_relaxed);
    struct { const char* name; HleFn fn; } const items[] = {
        {"_ZN2nn2os15InitializeFiberEPNS0_9FiberTypeEPFS2_PvES3_S3_mi", hle_initialize_fiber},
        {"_ZN2nn2os13FinalizeFiberEPNS0_9FiberTypeE", hle_finalize_fiber},
        {"_ZN2nn2os13SwitchToFiberEPNS0_9FiberTypeE", hle_switch_to_fiber},
        {"_ZN2nn2os15GetCurrentFiberEv", hle_get_current_fiber},
    };
    for (auto& it : items) {
        hle_register(it.name, it.fn);
        module_override_symbol(it.name);
    }
    hle_mark_fiber_switch(hle_switch_to_fiber);
    NXLOG_I("fiber", "nn::os fibers answered on the host (%zu entry points)", sizeof items / sizeof items[0]);
}

// Bring-up: every guest fiber the host knows, with the LR/SP it will resume at (a suspended fiber's LR is the guest
// address it stopped in). Answers "which fiber is asleep and where" without a debugger.
void fiber_dump(void (*cb)(void* user, uint64_t guest, uint64_t fn, uint64_t lr, uint64_t sp, int state), void* user) {
    std::lock_guard<std::mutex> lk(g_lock);
    for (auto& [guest, f] : g_by_guest) {
        if (!f) continue;
        const int state = f->done ? 2 : f->started ? 1 : 0;   // 0 not started, 1 suspended, 2 finished
        cb(user, guest, f->fn, f->ctx->x[30], f->ctx->x[31], state);
    }
}

}  // namespace nxrt



