// SPDX-License-Identifier: GPL-3.0-or-later
// The starvation guard (src/kernel/starvation_guard.cpp, debug note 422): a guest thread in the lowest priority band that the host leaves
// ready on its pinned processor, because ordinary programs keep that processor busy, gets a time slice at top priority now and then.
// Guest threads never run CHECK: results go through atomics and the test thread checks after the join.
#ifdef _WIN32
#include <windows.h>
#else
#include <sched.h>
#include "nxrt/win_compat.h"
#endif

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

#include "nxrt/abi.h"
#include "nxrt/config.h"
#include "nxrt/dispatch.h"
#include "nxrt/kernel.h"
#include "nxrt/memory.h"
#include "nxrt/svc.h"
#include "test_framework.h"
#include "../src/kernel/kernel_internal.h"

NXTEST_GROUP(kernel_starvation)

namespace k = nxrt::kernel;

namespace {

std::atomic<bool> g_stop{false};
std::atomic<uint64_t> g_work{0};

void spinning_guest(::Ctx*) {
    while (!g_stop.load(std::memory_order_relaxed)) g_work.fetch_add(1, std::memory_order_relaxed);
}

uint64_t cpu_ms(HANDLE h) {
    FILETIME c, e, kt, ut;
    if (!GetThreadTimes(h, &c, &e, &kt, &ut)) return 0;
    auto to_ms = [](const FILETIME& f) { return ((static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime) / 10000; };
    return to_ms(kt) + to_ms(ut);
}

void begin() {
    k::kernel_reset();
    nxrt::fn_clear();
    nxrt::svc_init();
    nxrt::mem::shutdown();
    nxrt::mem::init();
    nxrt::config_clear();
    g_stop = false;
    g_work = 0;
}

}  // namespace

NXTEST(boosts_a_lowest_band_thread_that_other_programs_starve) {
    begin();
    nxrt::config_set("sched", "affinity", "strict");   // the pinned placement of [sched] affinity = strict
    k::sched_reset_for_tests();
    const k::SchedInfo si = k::sched_info();
    if (!si.active) {
        nxtest::skip("the console core model is off on this machine");
        return;
    }
    const DWORD_PTR mask = static_cast<DWORD_PTR>(si.host_masks[0]);
    k::ThreadParams p;
    p.entry = 0x7100010000ull;
    nxrt::fn_register(p.entry, spinning_guest);
    p.stack_top = 0x7C00100000ull;
    p.prio = 59;                                   // nn::os 31: the lowest band
    p.core = 0;
    p.name = "starved";
    const uint32_t h = k::thread_create(p);
    REQUIRE(h != 0);
    // Six ordinary-priority spinners on the thread's processor, as a build or another program would be.
    std::vector<std::thread> hogs;
    std::atomic<bool> hogs_stop{false};
    struct StopHogs {   // on every way out: a running std::thread that is destroyed ends the program
        std::vector<std::thread>& threads;
        std::atomic<bool>& stop;
        ~StopHogs() {
            stop = true;
            for (auto& th : threads)
                if (th.joinable()) th.join();
        }
    } stop_hogs{hogs, hogs_stop};
    for (int i = 0; i < 6; i++)
        hogs.emplace_back([&] {
            SetThreadAffinityMask(GetCurrentThread(), mask);
            volatile uint64_t x = 0;
            while (!hogs_stop.load(std::memory_order_relaxed)) x += 1;
        });
    Sleep(200);
    REQUIRE(k::thread_start(h) == k::kOk);
    auto t = k::handle_as<k::KThread>(h);
    HANDLE host = static_cast<HANDLE>(t->host_handle);
    Sleep(3000);
    const uint64_t without = cpu_ms(host);               // no guard yet: the hogs outrank the lowest band
    const uint64_t boosts0 = k::starvation_boosts();
    k::starvation_guard_start();
    Sleep(4000);
    const uint64_t with = cpu_ms(host) - without;
    const uint64_t boosts = k::starvation_boosts() - boosts0;
    g_stop = true;
    hogs_stop = true;
    for (auto& th : hogs) th.join();
    k::starvation_guard_stop();
    k::kernel_reset();
    std::printf("    the starved thread used %llu ms of CPU in 3 s without the guard and %llu ms in 4 s with it (%llu boosts)\n", static_cast<unsigned long long>(without),
                static_cast<unsigned long long>(with), static_cast<unsigned long long>(boosts));
    // At a low process priority (nice) the bands lie close together and the thread gets its fair seventh: the problem is not there to show then,
    // and only the guard's own work below is tested.
    if (without >= 500) std::printf("    note: the hogs did not starve the thread on this run (low process priority?)\n");
    CHECK_MSG(boosts > 0, "the guard never boosted the starved thread");
    CHECK_MSG(with >= 800, "the starved thread got under 800 ms of CPU in 4 s with the guard: it does not keep the thread moving");
}

#ifndef _WIN32
// A boost gives a thread the real-time class where the user may have it. It has to leave it afterwards, and not hand it to threads it makes.
NXTEST(a_lowered_priority_leaves_the_real_time_class) {
    std::atomic<int> raised{-1}, child{-1}, lowered{-1};
    std::thread([&] {
        auto policy = [] { return sched_getscheduler(0) & ~SCHED_RESET_ON_FORK; };
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        raised = policy();
        std::thread([&] { child = policy(); }).join();
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
        lowered = policy();
    }).join();
    if (raised != SCHED_FIFO) {
        nxtest::skip("this user may not have real-time threads (ulimit -r)");
        return;
    }
    CHECK_EQ(child.load(), SCHED_OTHER);
    CHECK_EQ(lowered.load(), SCHED_OTHER);
}
#endif

// A thread that works a little and often looks ready at every poll now and then. Only one that waits for a processor is starved.
NXTEST(only_waiting_for_a_processor_counts_as_starved) {
    using k::detail::RunCount;
    using k::detail::starved_between;
    constexpr uint64_t ms = 1000000, window = 100 * ms;
    const RunCount a{5000 * ms, 700 * ms, 900};
    CHECK(!starved_between(a, {5015 * ms, 700 * ms, 911}, window));      // 15 ms of work in the window and no waiting: it slept the rest
    CHECK(!starved_between(a, {5010 * ms, 710 * ms, 911}, window));
    CHECK(!starved_between(a, {5100 * ms, 700 * ms, 900}, window));      // ran all the time
    CHECK(!starved_between(a, {5030 * ms, 770 * ms, 940}, window));      // waits a lot, but gets on
    CHECK(starved_between(a, {5006 * ms, 790 * ms, 902}, window));       // two short turns, waiting otherwise
    CHECK(starved_between(a, a, window));                                // never got a turn: the wait is only counted when it ends
    CHECK(!starved_between(a, {1 * ms, 0, 1}, window));                  // another thread under the same number
    CHECK(!starved_between(a, a, 0));
}
