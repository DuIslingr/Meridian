// SPDX-License-Identifier: GPL-3.0-or-later
// Kernel-level synchronisation with the semantics of the Horizon SVCs: ArbitrateLock/Unlock (guest mutex words),
// WaitProcessWideKeyAtomic/SignalProcessWideKey (condition variables), WaitForAddress/SignalToAddress, WaitSynchronization and
// CancelSynchronization. The recompiled SDK's nn::os mutexes and condition variables sit on these.
// Logic ported from SuperMarioWonderRecomp runtime/src/kernel.cpp (MIT, Copyright (c) 2026 BelmanteGu; see THIRD_PARTY_NOTICES.md),
// reworked: one SRWLOCK kernel lock, a condition variable per thread, waiters woken in priority order, a pending
// CancelSynchronization is remembered until the next wait.
#ifdef _WIN32
#include <windows.h>
#else
#include "nxrt/win_compat.h"
#endif

#include <algorithm>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <atomic>
#include <thread>
#include <unordered_map>
#include <vector>

#include "kernel_internal.h"
#include "../core/guest_word.h"
#include "nxrt/config.h"
#include "nxrt/gauge.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"

namespace nxrt::kernel {
namespace detail {

SRWLOCK g_k = SRWLOCK_INIT;

namespace {
std::vector<KThread*> g_sync_waiters;    // in WaitSynchronization: woken by any change of waitable state
std::vector<KThread*> g_mutex_waiters;   // waiting for a guest mutex word to be handed over
std::vector<KThread*> g_cv_waiters;      // waiting on a process-wide key
std::vector<KThread*> g_addr_waiters;    // WaitForAddress

struct Guard {
    Guard() {
        if (!g_occ_on) AcquireSRWLockExclusive(&g_k);
        else if (!TryAcquireSRWLockExclusive(&g_k)) occ_lock_contended();   // [kernel] occupancy: counts g_k contention
    }
    ~Guard() { ReleaseSRWLockExclusive(&g_k); }
};

void remove_from(std::vector<KThread*>& v, KThread* t) { v.erase(std::remove(v.begin(), v.end(), t), v.end()); }

using guest_word::Cas;
using guest_word::cas32;
using guest_word::store32;
uint32_t word_or_0(uint64_t a) {        // for reports
    uint32_t v = 0;
    return a && guest_word::load32(a, &v) ? v : 0;
}

// The calling guest thread, or a per-host-thread stand-in (tests and host threads that call kernel functions directly).
KThread& self() {
    if (KThread* t = current_thread()) return *t;
    static thread_local KThread host;
    return host;
}

// Highest priority (lowest number) first, FIFO among equals: the order in which Horizon hands a mutex over or signals a key.
KThread* pick_best(std::vector<KThread*>& v, uint64_t KThread::*field, uint64_t value) {
    KThread* best = nullptr;
    for (KThread* t : v)
        if (t->*field == value && (!best || t->prio < best->prio)) best = t;
    return best;
}

// Priority inheritance, the console's rule: a thread that holds a mutex runs at the priority of the most important thread waiting for it
// until it lets go, and lends that on when it waits for a mutex itself. Without it a background thread that holds a lock can be kept off
// its processor by threads of middling priority while the main thread waits for the lock.
// [kernel] priority_inheritance (env NXRT_KERNEL_PRIORITY_INHERITANCE, default on).

// The host priority t should have now.
int wanted_host_priority(const KThread& t) {
    if (t.aged.load(std::memory_order_seq_cst)) return THREAD_PRIORITY_TIME_CRITICAL;
    return sched_host_priority(__atomic_load_n(&t.prio, __ATOMIC_SEQ_CST));
}

// The calling thread's own priority went down while it held g_k. Lowered there and then, the host could take the processor from it with the
// lock held and every other thread waiting for that; so it does it once the lock is free. Declared before the Guard, which ends first.
thread_local bool g_lower_self = false;
struct LowerSelf {
    ~LowerSelf() {
        if (!g_lower_self) return;
        g_lower_self = false;
        KThread* me = current_thread();
        if (!me || !me->host_handle) return;
        // Another thread may lend it a priority meanwhile (with g_k held, the value before the host call): look again after each call, so
        // the last call made is always one for the value in force.
        for (int p = wanted_host_priority(*me);;) {
            SetThreadPriority(static_cast<HANDLE>(me->host_handle), p);
            const int now = wanted_host_priority(*me);
            if (now == p) break;
            p = now;
        }
    }
};

// Works out t's priority again from its own and its waiters', and goes on to the thread t itself waits for. g_k held.
void restore_priority(KThread* t) {
    while (t) {
        int p = t->base_prio;
        for (const KThread* w : g_mutex_waiters)
            if (w->lock_owner == t) p = std::min(p, w->prio);
        const int old = t->prio;
        if (p == old) return;
        __atomic_store_n(&t->prio, p, __ATOMIC_SEQ_CST);
        if (t->host_handle && !t->exited && !t->aged.load(std::memory_order_relaxed)) {
            const int band = sched_host_priority(p);
            if (band != sched_host_priority(old)) {
                if (p > old && t == current_thread()) g_lower_self = true;
                else SetThreadPriority(static_cast<HANDLE>(t->host_handle), band);
            }
        }
        t = t->lock_owner;
    }
}

bool inheritance_on() {      // first called before g_k is taken (config reads log)
    static const bool on = config_get_bool("kernel", "priority_inheritance", true);
    return on;
}

// A mutex whose holder is gone will never be let go. The console gives its waiters an error, which ends the game there and then; without it
// they stand still and nothing says why. Logged here, where the cause is still known. g_k held.
void note_lost_owner(const KThread& w, uint64_t addr, uint32_t owner, const char* what) {
    static std::atomic<int> told{0};
    if (told.fetch_add(1, std::memory_order_relaxed) < 20)
        NXLOG_E("kernel", "%s waits for the mutex at 0x%llx, held by thread handle 0x%x, which %s: the wait ends with an error", w.name.c_str(),
                static_cast<unsigned long long>(addr), owner, what);
}

// w joins the waiters of the mutex that the thread with this handle holds. False: that thread is gone. A value that never was a handle is no
// error here, unlike on the console: a port that starts its program without the SDK's boot parameters can have a main thread that signs its
// locks with 0, and it lets go of them like any other. g_k held.
// `signalled`: w comes from a condition variable, not by asking. A thread the holder signals goes before those that only got ahead of it
// because the holder needed time to wake up (KThread::late): the SDK's pools of sessions wake one waiter when an item comes back, and a thread
// that takes the item instead wakes nobody. (After ScarletNX e35f7e0b1.)
bool add_mutex_waiter(KThread& w, uint32_t owner, bool signalled) {
    const auto o = handle_as<KThread>(owner);
    if (!o && handle_was_closed(owner)) {
        note_lost_owner(w, w.wait_mutex, owner, "is closed");
        return false;
    }
    w.lock_owner = nullptr;
    w.lock_owner_handle = owner;
    w.late = !signalled && o && o->handed;
    const auto at = signalled ? std::find_if(g_mutex_waiters.begin(), g_mutex_waiters.end(), [&](const KThread* t) { return t->late && t->wait_mutex == w.wait_mutex; })
                              : g_mutex_waiters.end();
    g_mutex_waiters.insert(at, &w);
    // The pointer stays good: a thread object lives until its thread has ended, and that takes it out of here (thread_mark_exited).
    if (!inheritance_on() || !o || o->exited || o.get() == &w) return true;
    w.lock_owner = o.get();
    if (w.prio < o->prio) restore_priority(o.get());
    return true;
}

void remove_mutex_waiter(KThread& w) {
    const auto it = std::find(g_mutex_waiters.begin(), g_mutex_waiters.end(), &w);
    if (it == g_mutex_waiters.end()) return;
    g_mutex_waiters.erase(it);
    KThread* const owner = w.lock_owner;
    w.lock_owner = nullptr;
    if (owner && owner->prio < owner->base_prio) restore_priority(owner);
}

// Hands the mutex word at addr to its best waiter (or clears it). False: the word is not there any more; a waiter gets that as its answer
// too. g_k held.
bool unlock_mutex(uint64_t addr) {
    KThread* next = pick_best(g_mutex_waiters, &KThread::wait_mutex, addr);
    if (!next) return store32(addr, 0);
    int more = 0;
    for (KThread* t : g_mutex_waiters)
        if (t != next && t->wait_mutex == addr) {
            more++;
            t->late = false;                                   // from here on it has waited like the others
            t->lock_owner_handle = next->wait_tag & ~kHandleWaitMask;
            if (inheritance_on()) t->lock_owner = next;        // the best of them, so nothing it would have to be lent now
        }
    remove_mutex_waiter(*next);
    const bool there = store32(addr, next->wait_tag | (more ? kHandleWaitMask : 0));
    next->handed = there;
    wake_thread(*next, there ? kOk : kInvalidCurrentMemory);
    while (!there && more-- > 0) {          // nobody holds it who could hand it on: the others get the same answer
        KThread* const t = pick_best(g_mutex_waiters, &KThread::wait_mutex, addr);
        remove_mutex_waiter(*t);
        wake_thread(*t, kInvalidCurrentMemory);
    }
    return there;
}

// Monotonic nanoseconds from the registered console's tick frequency, split so the multiplication cannot overflow.
int64_t now_ns() {
    const uint64_t t = system_tick();
    const uint64_t hz = tick_hz();
    return static_cast<int64_t>((t / hz) * 1000000000ull + (t % hz) * 1000000000ull / hz);
}

// When a wait that starts now ends. "For ever" is often written as the largest number there is, which must not wrap into the past.
int64_t deadline(int64_t timeout_ns) {
    const int64_t now = now_ns();
    return timeout_ns > INT64_MAX - now ? INT64_MAX : now + timeout_ns;
}

// set_blocked_hook: the host thread that runs a hook while it is blocked in a kernel wait, and the hook.
std::atomic<DWORD> g_blocked_tid{0};
std::atomic<void (*)()> g_blocked_fn{nullptr};

int64_t qpc_now() {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return c.QuadPart;
}

// [kernel] wait_stats = <seconds> (env NXRT_KERNEL_WAIT_STATS, default 0 = off): per guest thread, how often it blocked in WaitForAddress,
// ArbitrateLock and WaitProcessWideKeyAtomic, for how long, and the wake latency (wake_thread to the thread running again with the kernel
// lock: the host's wake-up plus the lock), logged every <seconds>. Counted under g_k.
struct WaitStats {
    std::string name;
    int prio = 0, ideal = 0;
    uint64_t mask = 0;
    uint64_t waits[3] = {}, blocked[3] = {};           // per kind: blocks, QPC ticks blocked
    uint64_t woken = 0, spun = 0, lat_sum = 0, lat_max = 0, hist[8] = {};
};
constexpr int64_t kLatBoundsUs[7] = {5, 10, 20, 50, 100, 200, 500};
std::atomic<std::unordered_map<const KThread*, WaitStats>*> g_stats{nullptr};
std::unordered_map<const KThread*, int64_t> g_woken_at;   // g_k held; only while wait_stats is on

// [kernel] spin_us (env NXRT_KERNEL_SPIN_US, default 0 = off): a thread about to sleep in one of those waits first polls its wake flag
// this long with g_k released, so a signal that comes within it reaches the thread without the host's sleep and wake-up.
struct WaitTuning {
    int64_t hz = 1, spin = 0, stats_s = 0, lock_spin = 0;
};
void stats_report_loop(int64_t seconds);
const WaitTuning& wait_tuning() {      // first called before g_k is taken (config reads log)
    static const WaitTuning w = [] {
        WaitTuning v;
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        v.hz = f.QuadPart;
        const int64_t us = config_get_int("kernel", "spin_us", 0);
        v.spin = us > 0 ? us * v.hz / 1000000 : 0;
        v.stats_s = config_get_int("kernel", "wait_stats", 0);
        // [kernel] lock_spin_us (experiment, notes/threads.md): ArbitrateLock first polls the mutex word this long without the kernel lock and
        // returns (the guest retries its compare-and-swap) when the owner has released it, before it queues as a waiter. A queued waiter is
        // handed the mutex and owns it until the host wakes it (5-10 us), so contended locks convoy; a spinner never makes that hand-over.
        const int64_t lus = config_get_int("kernel", "lock_spin_us", 0);
        v.lock_spin = lus > 0 ? lus * v.hz / 1000000 : 0;
        if (v.lock_spin) NXLOG_I("kernel", "ArbitrateLock polls the mutex word %lld us before queueing ([kernel] lock_spin_us)", static_cast<long long>(lus));
        if (v.spin) NXLOG_I("kernel", "waits spin %lld us before sleeping ([kernel] spin_us)", static_cast<long long>(us));
        if (v.stats_s > 0) {
            g_stats.store(new std::unordered_map<const KThread*, WaitStats>, std::memory_order_release);
            std::thread(stats_report_loop, v.stats_s).detach();
        }
        return v;
    }();
    return w;
}

void stats_report_loop(int64_t seconds) {
    const double us_per_tick = 1e6 / static_cast<double>(wait_tuning().hz);
    for (;;) {
        Sleep(static_cast<DWORD>(seconds * 1000));
        std::unordered_map<const KThread*, WaitStats> snap;
        AcquireSRWLockExclusive(&g_k);
        snap.swap(*g_stats.load(std::memory_order_acquire));
        ReleaseSRWLockExclusive(&g_k);
        std::vector<const WaitStats*> rows;
        for (auto& kv : snap) rows.push_back(&kv.second);
        std::sort(rows.begin(), rows.end(), [](const WaitStats* a, const WaitStats* b) {
            return a->blocked[0] + a->blocked[1] + a->blocked[2] > b->blocked[0] + b->blocked[1] + b->blocked[2];
        });
        for (const WaitStats* s : rows) {
            const uint64_t n = s->waits[0] + s->waits[1] + s->waits[2];
            if (!n) continue;
            char hist[160];
            int len = 0;
            for (int i = 0; i < 8 && s->woken; i++)
                len += std::snprintf(hist + len, sizeof hist - len, "%s%s%lld %.0f%%", i ? ", " : "", i < 7 ? "<" : ">=",
                                     static_cast<long long>(kLatBoundsUs[i < 7 ? i : 6]), 100.0 * s->hist[i] / s->woken);
            NXLOG_I("kernel", "waits in %llds: %s (prio %d, core %d of %llx) blocked %llu times %.1f ms (address %llu %.1f ms, mutex %llu %.1f ms, cv %llu %.1f ms), "
                    "spin caught %llu; woken %llu, wake latency mean %.1f us max %.0f us (us: %s)", static_cast<long long>(seconds), s->name.c_str(), s->prio,
                    s->ideal, static_cast<unsigned long long>(s->mask),
                    static_cast<unsigned long long>(n), (s->blocked[0] + s->blocked[1] + s->blocked[2]) * us_per_tick / 1000.0,
                    static_cast<unsigned long long>(s->waits[0]), s->blocked[0] * us_per_tick / 1000.0, static_cast<unsigned long long>(s->waits[1]),
                    s->blocked[1] * us_per_tick / 1000.0, static_cast<unsigned long long>(s->waits[2]), s->blocked[2] * us_per_tick / 1000.0,
                    static_cast<unsigned long long>(s->spun), static_cast<unsigned long long>(s->woken),
                    s->woken ? s->lat_sum * us_per_tick / static_cast<double>(s->woken) : 0.0, s->lat_max * us_per_tick, s->woken ? hist : "-");
        }
    }
}

}  // namespace

// Sleeps for ns (< 0: until woken). Windows counts whole milliseconds, rounded up so that a wait never ends early; a futex takes the
// console's nanoseconds as they are (a game that polls with 100 us timeouts got ten times fewer looks).
bool sleep_cv(KThread& t, int64_t ns) {
#ifdef _WIN32
    const int64_t ms = ns < 0 ? -1 : (ns + 999999) / 1000000;
    return SleepConditionVariableSRW(thread_cv(t), &g_k, ms < 0 ? INFINITE : static_cast<DWORD>(std::min<int64_t>(ms, 0x7FFFFFFE)), 0);
#else
    return nx_sleep_cv_ns(thread_cv(t), &g_k, ns);
#endif
}

// One sleep on t's condition variable (g_k held, released while sleeping). On the thread set_blocked_hook names it sleeps 10 ms at most and,
// when that runs out, calls the hook with g_k released. Every caller loops and re-checks its condition, so a wake that comes while the hook
// runs is not lost.
void sleep_locked(KThread& t, int64_t ns) {
    void (*fn)() = g_blocked_fn.load(std::memory_order_acquire);
    if (fn && GetCurrentThreadId() == g_blocked_tid.load(std::memory_order_relaxed)) {
        // By the time that has passed, not only when the wait runs out: a thread that is woken all the time would never call it otherwise.
        static int64_t last = 0;                 // only this one thread comes here
        const bool woken = sleep_cv(t, ns < 0 ? 10'000'000 : std::min<int64_t>(ns, 10'000'000));
        const int64_t now = now_ns();
        if (!woken || now - last >= 10'000'000) {
            last = now;
            ReleaseSRWLockExclusive(&g_k);
            fn();
            AcquireSRWLockExclusive(&g_k);
        }
        return;
    }
    sleep_cv(t, ns);
}

// Parks the calling thread while svcSetThreadActivity has it paused. A thread inside lifted code can't be stopped from outside without
// risking a host lock it holds, so it stops at its next system call, or at the end of the one it is in.
void park_if_paused(KThread& t) {
    if (!t.paused.load(std::memory_order_acquire)) return;
    Guard g;
    t.parked = true;
    if (t.pauser) WakeAllConditionVariable(thread_cv(t));       // the pauser waits on this thread's variable
    while (t.paused.load(std::memory_order_relaxed)) sleep_cv(t, -1);
    t.parked = false;
}

// Pauses or resumes a thread. Pausing gives it a moment to arrive at a point where its registers hold still: a garbage collector reads them
// next. A thread asleep in a wait counts as stopped, it can't return to the game before it is resumed.
uint32_t set_paused(KThread& t, bool pause) {
    Guard g;
    if (t.exited || !t.started || t.paused.load(std::memory_order_relaxed) == pause) return kInvalidState;
    t.paused.store(pause, std::memory_order_release);
    if (!pause) {
        WakeAllConditionVariable(thread_cv(t));
        return kOk;
    }
    // Inside a call into the runtime it does not move its registers, so 20 ms are enough there; in the game's own code it gets longer.
    const int64_t start = now_ns();
    bool moving = false;
    ++t.pauser;
    while (t.paused.load(std::memory_order_relaxed) && !t.parked && !t.blocked && !t.exited) {
        // Read like a word of the game's: the registers are part of a fiber, which its thread may end meanwhile.
        const ::Ctx* ctx = t.active_ctx.load(std::memory_order_acquire);
        uint64_t import = 0;
        moving = ctx && guest_word::load64(reinterpret_cast<uint64_t>(ctx) + offsetof(::Ctx, in_import), &import) && !import;
        const int64_t rem = start + (moving ? 500'000'000 : 20'000'000) - now_ns();
        if (rem <= 0) break;
        sleep_cv(t, std::min<int64_t>(rem, 1'000'000));
    }
    if (moving && !t.parked && !t.blocked && !t.exited && t.paused.load(std::memory_order_relaxed)) {
        static std::atomic<int> told{0};
        if (told.fetch_add(1, std::memory_order_relaxed) < 20)
            NXLOG_W("sched", "%s was paused but still runs: it has made no system call for 500 ms, and its registers are read while they change",
                    t.name.c_str());
    }
    --t.pauser;
    return kOk;
}

// Waits (g_k held, released while sleeping) until t.wake or the timeout; false on timeout.
bool block_on_wake(KThread& t, int64_t timeout_ns, int kind) {
    const int64_t until = timeout_ns < 0 ? 0 : deadline(timeout_ns);
    if (t.wake) return true;
    const WaitTuning& wt = wait_tuning();
    auto* stats = g_stats.load(std::memory_order_relaxed);
    const int64_t t0 = stats || wt.spin ? qpc_now() : 0;
    bool spun = false, slept = false;
    if (g_occ_on) occ_block(t, kind);
    if (wt.spin && timeout_ns != 0) {
        int64_t end = t0 + wt.spin;
        if (timeout_ns > 0 && timeout_ns < 1000000000) end = std::min(end, t0 + timeout_ns * wt.hz / 1000000000);
        ReleaseSRWLockExclusive(&g_k);
        while (!__atomic_load_n(&t.wake, __ATOMIC_ACQUIRE) && qpc_now() < end) YieldProcessor();
        AcquireSRWLockExclusive(&g_k);
        spun = t.wake;
    }
    auto done = [&](bool ok) {
        if (g_occ_on) occ_unblock(t);
        if (stats) {
            const int64_t now = qpc_now();
            WaitStats& s = (*stats)[&t];
            if (s.name.empty()) s.name = t.name;
            s.prio = t.prio, s.ideal = t.ideal_core, s.mask = t.core_mask;
            s.waits[kind]++;
            s.blocked[kind] += static_cast<uint64_t>(now - t0);
            s.spun += spun;
            auto w = g_woken_at.find(&t);
            if (ok && slept && w != g_woken_at.end()) {
                const uint64_t lat = static_cast<uint64_t>(std::max<int64_t>(0, now - w->second));
                const double us = static_cast<double>(lat) * 1e6 / static_cast<double>(wt.hz);
                int b = 0;
                while (b < 7 && us >= static_cast<double>(kLatBoundsUs[b])) b++;
                s.woken++, s.lat_sum += lat, s.lat_max = std::max(s.lat_max, lat), s.hist[b]++;
            }
            if (w != g_woken_at.end()) g_woken_at.erase(w);
        }
        return ok;
    };
    while (!t.wake) {
        int64_t rem = -1;
        if (timeout_ns >= 0) {
            rem = until - now_ns();
            if (rem <= 0) return done(false);
        }
        t.blocked = true;
        sleep_locked(t, rem);
        t.blocked = false;
        slept = true;
    }
    return done(true);
}

void wake_thread(KThread& t, uint32_t result) {
    __atomic_store_n(&t.wake, true, __ATOMIC_RELEASE);     // read without g_k by a thread spinning in block_on_wake
    t.wait_result = result;
    if (g_stats.load(std::memory_order_relaxed)) g_woken_at[&t] = qpc_now();
    if (g_occ_on && t.occ_group == 1) occ_main_woken();
    WakeConditionVariable(thread_cv(t));
}

void set_base_priority(KThread& t, int prio) {
    LowerSelf ls;
    Guard g;
    t.base_prio = prio;
    restore_priority(&t);
}

void apply_host_priority(KThread& t) {
    Guard g;
    if (t.host_handle && !t.exited) SetThreadPriority(static_cast<HANDLE>(t.host_handle), wanted_host_priority(t));
}

void test_set_handed(KThread& t, bool handed) {
    Guard g;
    t.handed = handed;
}

void set_aged(KThread& t, bool aged) {
    Guard g;
    t.aged = aged;
    if (t.host_handle && !t.exited) SetThreadPriority(static_cast<HANDLE>(t.host_handle), wanted_host_priority(t));
}

namespace {
// The waiters of the mutexes the thread with this handle held get the error of the console for a holder that is gone. g_k held.
void fail_waiters_of(uint32_t h) {
    for (size_t i = 0; i < g_mutex_waiters.size();) {
        KThread* const w = g_mutex_waiters[i];
        if (w->lock_owner_handle != h) {
            i++;
            continue;
        }
        note_lost_owner(*w, w->wait_mutex, h, "ended without letting go");
        w->lock_owner = nullptr;
        g_mutex_waiters.erase(g_mutex_waiters.begin() + static_cast<std::ptrdiff_t>(i));
        wake_thread(*w, kInvalidState);
    }
}
}  // namespace

// The handle of a thread that has ended is closed: nobody can let go of its mutexes for it now. Until then the waiters wait on, as on the
// console: a program may still put things right.
void thread_handle_closed(uint32_t h) {
    Guard g;
    fail_waiters_of(h);
}

void thread_mark_exited(KThread& t) {
    Guard g;
    t.exited = true;
    for (KThread* w : g_mutex_waiters)
        if (w->lock_owner == &t) w->lock_owner = nullptr;      // it ended with the mutex held: nobody left to lend a priority to
    if (t.handle && !handle_get(t.handle)) fail_waiters_of(t.handle);     // its handle was closed while it still ran
    if (g_occ_on) occ_exit(t);
    for (KThread* w : g_sync_waiters) WakeConditionVariable(thread_cv(*w));
}

void sync_reset() {
    Guard g;
    g_sync_waiters.clear();
    g_mutex_waiters.clear();
    g_cv_waiters.clear();
    g_addr_waiters.clear();
}

}  // namespace detail

using namespace detail;

size_t waiting_for_test() {
    Guard g;
    return g_addr_waiters.size() + g_cv_waiters.size() + g_mutex_waiters.size() + g_sync_waiters.size();
}

std::string sync_wait_report() {
    // Called from the watchdog thread while the process may be frozen: never block on the kernel lock.
    if (!TryAcquireSRWLockExclusive(&g_k)) return "kernel sync report: the kernel lock is held (a thread is inside a sync call)\n";
    struct Release { ~Release() { ReleaseSRWLockExclusive(&g_k); } } release;
    std::string out = "kernel sync waiters:\n";
    char b[256];
    auto list = [&](const char* kind, const std::vector<KThread*>& v, uint64_t KThread::*field) {
        int dumped = 0;
        for (KThread* t : v) {
            const uint64_t a = t->*field;
            // For a condition-variable wait the mutex word says who holds it (the owner's tag): that is the other half of the deadlock.
            std::snprintf(b, sizeof b, "  %-18s %s (guest %llu) address 0x%llx value 0x%08x tag 0x%x wake %d mutex 0x%llx = 0x%08x\n", kind,
                          t->name.c_str(), static_cast<unsigned long long>(t->id), static_cast<unsigned long long>(a), word_or_0(a), t->wait_tag,
                          t->wake ? 1 : 0, static_cast<unsigned long long>(t->wait_mutex), word_or_0(t->wait_mutex));
            out += b;
            // What the waiter is parked on: a SystemEvent has its type byte at +0x28 and its key at +0x20, so 0x60 bytes from
            // the key - 0x20 show the handle and any vtable the object carries (a name is not enough: this game waits on objects
            // of its own as well as on ours).
            if (a && dumped < 4 && (a & 3) == 0) {
                ++dumped;
                for (int row = 0; row < 4; ++row) {
                    const uint64_t base = a - 0x20 + static_cast<uint64_t>(row) * 16;
                    char hex[3 * 16 + 1] = {};
                    char asc[17] = {};
                    uint8_t bytes[16];
                    SIZE_T got = 0;
                    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(static_cast<uintptr_t>(base)), bytes, 16, &got) || got != 16)
                        continue;       // the page before the key need not be there
                    for (int i = 0; i < 16; ++i) {
                        const uint8_t byte = bytes[i];
                        std::snprintf(hex + i * 3, 4, "%02x ", byte);
                        asc[i] = byte >= 32 && byte < 127 ? static_cast<char>(byte) : '.';
                    }
                    std::snprintf(b, sizeof b, "      %llx-20+%02x  %s %s\n", static_cast<unsigned long long>(a), row * 16, hex, asc);
                    out += b;
                }
            }
        }
    };
    list("WaitForAddress", g_addr_waiters, &KThread::wait_addr);
    list("process-wide key", g_cv_waiters, &KThread::wait_key);
    list("mutex hand-over", g_mutex_waiters, &KThread::wait_mutex);
    std::snprintf(b, sizeof b, "  WaitSynchronization waiters: %zu\n", g_sync_waiters.size());
    out += b;
    return out;
}

// The first pages are never mapped: a null object's member is an error for the game, not a crash of the host. The whole map is not asked, this
// runs some hundred thousand times a second.
static bool no_word(uint64_t addr) { return addr < 0x10000; }

uint32_t arbitrate_lock(uint32_t owner, uint64_t addr, uint32_t tag) {
    if (addr & 3) return kInvalidAddress;
    if (no_word(addr)) return kInvalidCurrentMemory;
    const WaitTuning& wt = wait_tuning();
    inheritance_on();
    if (wt.lock_spin) {
        const int64_t end = qpc_now() + wt.lock_spin;
        uint32_t v = 0;
        for (uint32_t i = 0; guest_word::load32(addr, &v) && v == (owner | kHandleWaitMask); i++) {
            if ((i & 15) == 15 && qpc_now() >= end) break;
            YieldProcessor();
        }
    }
    Guard g;
    KThread& me = self();
    uint32_t word = 0;
    if (!guest_word::load32(addr, &word)) return kInvalidCurrentMemory;
    if (word != (owner | kHandleWaitMask)) return kOk;      // the owner already released it: the caller retries in guest code
    me.wake = false;
    me.wait_result = 0;
    me.wait_mutex = addr;
    me.wait_tag = tag;
    if (!add_mutex_waiter(me, owner, false)) return kInvalidHandle;
    block_on_wake(me, -1, 1);
    me.handed = false;
    return me.wait_result;
}

uint32_t arbitrate_unlock(uint64_t addr) {
    if (addr & 3) return kInvalidAddress;
    if (no_word(addr)) return kInvalidCurrentMemory;
    inheritance_on();
    LowerSelf ls;
    Guard g;
    return unlock_mutex(addr) ? kOk : kInvalidCurrentMemory;
}

uint32_t wait_process_wide_key(uint64_t mutex, uint64_t key, uint32_t tag, int64_t timeout_ns) {
    if (mutex & 3) return kInvalidAddress;
    key &= ~uint64_t{3};
    if (no_word(mutex) || no_word(key)) return kInvalidCurrentMemory;
    wait_tuning();
    inheritance_on();
    LowerSelf ls;
    Guard g;
    KThread& me = self();
    // Like Horizon: the condition variable's "has waiters" word is written BEFORE the mutex is released. The SDK's Signal/Broadcast
    // read that word in guest code and skip the SVC when it is 0; the other order lost wake-ups (Wonder: a thread took the freed mutex,
    // posted, saw 0, and the waiter then slept forever).
    me.wake = false;
    me.wait_mutex = mutex;
    me.wait_key = key;
    me.wait_tag = tag;
    me.wait_result = 0;
    if (!store32(key, 1)) return kInvalidCurrentMemory;
    g_cv_waiters.push_back(&me);
    if (!unlock_mutex(mutex)) {
        remove_from(g_cv_waiters, &me);
        return kInvalidCurrentMemory;
    }
    const bool woken = timeout_ns != 0 && block_on_wake(me, timeout_ns, 2);
    me.handed = false;
    if (!woken) {
        // Timed out (not handed the mutex): leave the condition variable or the mutex queue a signal moved us to, return without
        // the mutex (the SDK re-locks it itself: TimedWait -> InternalCriticalSection::Enter).
        remove_from(g_cv_waiters, &me);
        remove_mutex_waiter(me);
        // The key word is left alone, as on the console: only a signal clears it. A signal may have ended this wait already, and its thread
        // may have freed the object the word was in. A 1 left behind costs one signal that finds nobody.
        return kTimedOut;
    }
    return me.wait_result;
}

namespace {
std::mutex g_watch_mu;
std::vector<uint64_t> g_watch;
}  // namespace

void watch_system_event(uint64_t ev) {
    if (!ev) return;
    std::lock_guard<std::mutex> lk(g_watch_mu);
    if (g_watch.size() < 8 && std::find(g_watch.begin(), g_watch.end(), ev) == g_watch.end()) g_watch.push_back(ev);
}

void clear_watched_system_events() {
    std::lock_guard<std::mutex> lk(g_watch_mu);
    g_watch.clear();
}

size_t watched_system_events(uint64_t* out, size_t max) {
    std::lock_guard<std::mutex> lk(g_watch_mu);
    const size_t n = std::min(max, g_watch.size());
    std::copy(g_watch.begin(), g_watch.begin() + static_cast<ptrdiff_t>(n), out);
    return n;
}

bool any_waiter_on(uint64_t key) {
    Guard g;
    return std::any_of(g_cv_waiters.begin(), g_cv_waiters.end(), [&](KThread* t) { return t->wait_key == key; });
}

void signal_system_event(uint64_t ev) {
    if (!ev) return;
    // +0x20 is the futex word of nn::os::SystemEventType: waiters park on it, so signal there as the console does. The handle
    // covers the callers that wait on the readable handle instead (services attach host events that way).
    // The type byte at +0x28 picks manual (0) or auto (1) clear; both keep the signalled word at +0x10 and park waiters on the
    // process-wide key at +0x20 - read off the lifted nn::os::SignalSystemEvent (sdk 0x75000866f8): it locks +0x1C, sets the low
    // byte of +0x10 when that is 0, then wakes +0x20. A wake without that byte leaves the waiter sleeping again (measured: the
    // movie player stayed parked on its own key for 10 s while every signal arrived).
    if (!(*reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(ev + 0x10))))
        *reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(ev + 0x10)) = 1;
    {
        static std::atomic<uint64_t> n{0};
        const uint64_t k = n.fetch_add(1);
        if (k < 8 || k % 600 == 0) NXLOG_I("kernel", "signal_system_event 0x%llx: futex 0x%llx (call %llu)", static_cast<unsigned long long>(ev),
                                          static_cast<unsigned long long>(ev + 0x20), static_cast<unsigned long long>(k));
    }
    // The SDK signals under the event's critical section at +0x1C, which makes check-and-sleep atomic against a signal. We are
    // outside guest code, so a signal that lands between the waiter's check and its sleep is lost: set the word and wake again
    // while a waiter is still parked there (a bounded retry, not a spin).
    for (int attempt = 0; attempt < 4 && any_waiter_on(ev + 0x20); ++attempt) {
        *reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(ev + 0x10)) = 1;
        signal_process_wide_key(ev + 0x20, 1);
        if (attempt + 1 < 4) SwitchToThread();
    }
    const uint32_t h = *reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(ev));
    if (h) {
        auto k = handle_as<KEvent>(h);
        if (k) {
            signal_event(*k->state);
        }
    }
}

uint32_t signal_process_wide_key(uint64_t key, int32_t count) {
    key &= ~uint64_t{3};
    if (no_word(key)) return kInvalidCurrentMemory;
    inheritance_on();
    Guard g;
    int n = 0;
    while (count <= 0 || n < count) {
        KThread* t = pick_best(g_cv_waiters, &KThread::wait_key, key);
        if (!t) break;
        remove_from(g_cv_waiters, t);
        n++;
        // Try to give it the mutex right away.
        for (;;) {
            uint32_t v = 0;
            Cas done = guest_word::load32(t->wait_mutex, &v) ? Cas::Done : Cas::Gone;
            if (done == Cas::Done && (v == 0 || !(v & kHandleWaitMask))) done = cas32(t->wait_mutex, v, v == 0 ? t->wait_tag : v | kHandleWaitMask);
            if (done == Cas::Other) continue;
            if (done == Cas::Gone) wake_thread(*t, kInvalidCurrentMemory);     // the mutex's page has gone since: the waiter gets the error
            else if (v == 0) {
                t->handed = true;
                wake_thread(*t);
            } else if (!add_mutex_waiter(*t, v & ~kHandleWaitMask, true)) wake_thread(*t, kInvalidState);
            break;
        }
    }
    bool others = std::any_of(g_cv_waiters.begin(), g_cv_waiters.end(), [&](KThread* t) { return t->wait_key == key; });
    if (!others && !store32(key, 0)) return kInvalidCurrentMemory;
    return kOk;
}

uint32_t wait_for_address(uint64_t addr, uint32_t type, int64_t value64, int64_t timeout_ns) {
    const int32_t value = static_cast<int32_t>(value64);
    if (addr & (type == 3 ? 7 : 3)) return kInvalidAddress;
    if (type > 3) return kInvalidEnum;
    if (no_word(addr)) return kInvalidCurrentMemory;
    wait_tuning();
    Guard g;
    KThread& me = self();
    uint32_t word = 0;
    uint64_t word64 = 0;
    if (type == 3 ? !guest_word::load64(addr, &word64) : !guest_word::load32(addr, &word)) return kInvalidCurrentMemory;
    int32_t cur = static_cast<int32_t>(word);
    switch (type) {
        case 0:  // WaitIfLessThan
            if (!(cur < value)) return kInvalidState;
            break;
        case 1:  // DecrementAndWaitIfLessThan: one atomic step, as the kernel's exclusive load/store loop (guest threads change the word
                 // with their own atomics without the kernel lock; a plain load and store lost their updates)
            for (;;) {
                if (!(cur < value)) return kInvalidState;
                const Cas done = cas32(addr, static_cast<uint32_t>(cur), static_cast<uint32_t>(cur) - 1u);
                if (done == Cas::Done) break;
                if (done == Cas::Gone || !guest_word::load32(addr, &word)) return kInvalidCurrentMemory;
                cur = static_cast<int32_t>(word);
            }
            break;
        case 2:  // WaitIfEqual
            if (cur != value) return kInvalidState;
            break;
        case 3:  // WaitIfEqual64 (after ScarletNX fae2c6715)
            if (static_cast<int64_t>(word64) != value64) return kInvalidState;
            break;
    }
    if (timeout_ns == 0) return kTimedOut;
    me.wake = false;
    me.wait_addr = addr;
    me.wait_result = 0;
    g_addr_waiters.push_back(&me);
    if (!block_on_wake(me, timeout_ns)) {
        remove_from(g_addr_waiters, &me);
        return kTimedOut;
    }
    return me.wait_result;
}

uint32_t signal_to_address(uint64_t addr, uint32_t type, int32_t value, int32_t count) {
    if (addr & 3) return kInvalidAddress;
    if (type > 2) return kInvalidEnum;
    if (type != 0 && no_word(addr)) return kInvalidCurrentMemory;     // a plain signal does not read the word
    Guard g;
    int waiters = static_cast<int>(std::count_if(g_addr_waiters.begin(), g_addr_waiters.end(), [&](KThread* t) { return t->wait_addr == addr; }));
    switch (type) {
        case 0:  // Signal
            break;
        case 1:  // SignalAndIncrementIfEqual
            if (const Cas done = cas32(addr, static_cast<uint32_t>(value), static_cast<uint32_t>(value) + 1u); done != Cas::Done)
                return done == Cas::Gone ? kInvalidCurrentMemory : kInvalidState;
            break;
        case 2: {  // SignalAndModifyByWaitingCountIfEqual
            int32_t updated;
            if (count <= 0)
                updated = waiters ? value - 1 : value + 1;
            else if (waiters)
                updated = waiters <= count ? value - 1 : value;
            else
                updated = value + 1;
            if (const Cas done = cas32(addr, static_cast<uint32_t>(value), static_cast<uint32_t>(updated)); done != Cas::Done)
                return done == Cas::Gone ? kInvalidCurrentMemory : kInvalidState;
            break;
        }
    }
    int n = 0;
    while (count <= 0 || n < count) {
        KThread* t = pick_best(g_addr_waiters, &KThread::wait_addr, addr);
        if (!t) break;
        remove_from(g_addr_waiters, t);
        wake_thread(*t);
        n++;
    }
    return kOk;
}

uint32_t wait_synchronization(const uint32_t* handles, int32_t count, int64_t timeout_ns, int32_t* index_out) {
    if (count < 0 || count > 0x40) return kOutOfRange;
    std::vector<std::shared_ptr<KObject>> objs;
    for (int i = 0; i < count; i++) {
        auto o = handles[i] == kPseudoCurrentThread ? nullptr : handle_get(handles[i]);
        if (!o || !o->waitable()) {        // the console refuses a pseudo handle, an event's writable end, a session or a shared memory the same way
            if (index_out) *index_out = -1;
            return kInvalidHandle;
        }
        objs.push_back(std::move(o));
    }
    auto ready = [&]() -> int {
        for (int i = 0; i < count; i++)
            if (objs[i]->signaled()) return i;
        return -1;
    };
    const int64_t until = timeout_ns <= 0 ? 0 : deadline(timeout_ns);
    Guard g;
    KThread& me = self();
    // On the console a signal ends the wait of every thread that waits at that moment, also when the event is cleared again before one of
    // them runs: the counts tell (as nn::os events do in os/sync.cpp).
    uint32_t before[0x40];
    for (int i = 0; i < count; i++) before[i] = objs[i]->signals();
    auto passed = [&]() -> int {
        for (int i = 0; i < count; i++)
            if (objs[i]->signals() != before[i]) return i;
        return -1;
    };
    g_sync_waiters.push_back(&me);
    struct Leave {
        KThread* t;
        ~Leave() { remove_from(g_sync_waiters, t); }
    } leave{&me};
    for (;;) {
        int i = ready();
        if (i >= 0) {
            if (index_out) *index_out = i;
            objs[i]->consume();
            return kOk;
        }
        if (i = passed(); i >= 0) {
            if (index_out) *index_out = i;
            return kOk;
        }
        if (timeout_ns == 0) return kTimedOut;
        if (me.cancel_sync) {   // after the signals and the poll, which leave a cancel for the next wait (the console's order)
            me.cancel_sync = false;
            return kCancelled;
        }
        int64_t rem = -1;
        if (timeout_ns > 0) {
            rem = until - now_ns();
            if (rem <= 0) return kTimedOut;
        }
        me.blocked = true;
        sleep_locked(me, rem);
        me.blocked = false;
    }
}

namespace detail {
void (*blocked_hook_here())() {
    void (*fn)() = g_blocked_fn.load(std::memory_order_acquire);
    return fn && GetCurrentThreadId() == g_blocked_tid.load(std::memory_order_relaxed) ? fn : nullptr;
}
}  // namespace detail

void set_blocked_hook(uint32_t host_tid, void (*fn)()) {
    g_blocked_tid.store(host_tid, std::memory_order_relaxed);
    g_blocked_fn.store(fn, std::memory_order_release);
}

uint32_t cancel_synchronization(uint32_t thread_handle) {
    auto t = handle_as<KThread>(thread_handle);
    if (!t) return kInvalidHandle;
    Guard g;
    t->cancel_sync = true;
    if (std::find(g_sync_waiters.begin(), g_sync_waiters.end(), t.get()) != g_sync_waiters.end()) WakeConditionVariable(thread_cv(*t));
    return kOk;
}

void notify_waitable_changed() {
    Guard g;
    for (KThread* t : g_sync_waiters) WakeConditionVariable(thread_cv(*t));
}

void signal_event(EventState& e) {
    Guard g;
    e.signals.fetch_add(1, std::memory_order_relaxed);
    e.signaled = true;
    for (KThread* t : g_sync_waiters) WakeConditionVariable(thread_cv(*t));
}

// ---- gauges (include/nxrt/gauge.h): wait-queue lengths ----
namespace {
// Removes its gauge when the file's statics are torn down (declared after the wait queues, so it goes first).
struct GaugeHook {
    const char* name;
    GaugeHook(const char* n, std::function<int64_t()> f) : name(n) { nxrt::gauge_register(n, std::move(f)); }
    ~GaugeHook() { nxrt::gauge_unregister(name); }
};

// Length of one wait queue under the kernel lock. The sampler never waits for the kernel lock: -1 while a thread holds it.
int64_t queue_len(const std::vector<KThread*>& v) {
    if (!TryAcquireSRWLockExclusive(&g_k)) return -1;
    const int64_t n = static_cast<int64_t>(v.size());
    ReleaseSRWLockExclusive(&g_k);
    return n;
}

GaugeHook gauge_wait_sync("kernel.waiters_sync", [] { return queue_len(g_sync_waiters); });
GaugeHook gauge_wait_mutex("kernel.waiters_mutex", [] { return queue_len(g_mutex_waiters); });
GaugeHook gauge_wait_cv("kernel.waiters_cv", [] { return queue_len(g_cv_waiters); });
GaugeHook gauge_wait_addr("kernel.waiters_addr", [] { return queue_len(g_addr_waiters); });
}  // namespace

}  // namespace nxrt::kernel