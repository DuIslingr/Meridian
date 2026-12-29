// SPDX-License-Identifier: GPL-3.0-or-later
// nn::os fibers (src/core/fiber_hle.cpp): a fiber runs on its own registers, also on another thread than the one that made it or last ran it.
#ifdef _WIN32
#include <windows.h>
#else
#include "nxrt/win_compat.h"
#endif

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <set>

#include "nxrt/abi.h"
#include "nxrt/config.h"
#include "nxrt/dispatch.h"
#include "nxrt/eh.h"
#include "nxrt/kernel.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include "nxrt/svc.h"
#include "test_framework.h"

namespace nxrt {
void install_fiber_hle();
uint32_t fiber_record_offset(const uint32_t code[4]);
void fiber_record_use(uint32_t offset);
}

NXTEST_GROUP(fiber_hle)

namespace k = nxrt::kernel;
namespace mem = nxrt::mem;

namespace {

constexpr uint64_t kFiber = 0x7100200000ull, kFiberEntry = 0x7100010000ull, kThreadA = 0x7100010010ull, kThreadB = 0x7100010020ull;

struct Seen {
    std::atomic<uint64_t> tpidr[3]{}, arg{0}, x19{0}, sp{0};
    std::atomic<bool> same_ctx[3]{}, own_ctx{false};
    std::atomic<uint64_t> a_x19{0}, b_x19{0}, a_x0{1}, current{0};
    std::atomic<uint64_t> a_tpidr{0}, b_tpidr{0};
    std::atomic<int> stage{0};
} g;

void hle(::Ctx* c, const char* name) { nxrt::hle_lookup(name)(c); }
void switch_to(::Ctx* c, uint64_t fiber) {
    c->x[0] = fiber;
    hle(c, "_ZN2nn2os13SwitchToFiberEPNS0_9FiberTypeE");
}

void look(int i, ::Ctx* c) {
    g.tpidr[i] = c->tpidr;
    g.same_ctx[i] = k::current_ctx() == c;
}

// Runs a first time on thread A and is resumed on thread B.
void fiber_body(::Ctx* c) {
    g.arg = c->x[0];
    g.sp = c->x[31];
    g.own_ctx = c != &k::current_thread()->ctx;
    look(0, c);
    c->x[19] = 0xF1BE;
    switch_to(c, 0);                    // back to thread A's own fiber
    look(1, c);                         // now on B
    g.x19 = c->x[19];
    hle(c, "_ZN2nn2os15GetCurrentFiberEv");
    g.current = c->x[0];
    c->x[0] = 0;                        // the entry returns null: back to whoever resumed it
}

void thread_a(::Ctx* c) {
    g.a_tpidr = c->tpidr;
    c->x[19] = 0xAAAA;
    c->x[0] = kFiber, c->x[1] = kFiberEntry, c->x[2] = 0x1234, c->x[3] = 0x7C00300000ull, c->x[4] = 0x10008, c->x[5] = 0;
    hle(c, "_ZN2nn2os15InitializeFiberEPNS0_9FiberTypeEPFS2_PvES3_S3_mi");
    switch_to(c, kFiber);
    look(2, c);
    g.a_x0 = c->x[0];
    g.a_x19 = c->x[19];
    g.stage = 1;
    while (g.stage < 2) Sleep(1);       // alive while the fiber runs on B: it must not write here
    if (c->x[19] != 0xAAAA) g.a_x19 = 0;
}

void thread_b(::Ctx* c) {
    while (g.stage < 1) Sleep(1);
    g.b_tpidr = c->tpidr;
    c->x[19] = 0xBBBB;
    switch_to(c, kFiber);
    g.b_x19 = c->x[19];
    g.stage = 2;
}

uint32_t start(uint64_t entry, nxrt::GuestFn fn, uint64_t sp) {
    nxrt::fn_register(entry, fn);
    k::ThreadParams p;
    p.entry = entry;
    p.stack_top = sp;
    p.name = "fiber-test";
    const uint32_t h = k::thread_create(p);
    k::thread_start(h);
    return h;
}

}  // namespace

NXTEST(a_fiber_keeps_its_registers_on_another_thread) {
    k::kernel_reset();
    nxrt::fn_clear();
    nxrt::svc_init();
    nxrt::modules_unload_all();
    mem::shutdown();
    mem::init();
    nxrt::config_clear();
    nxrt::install_fiber_hle();
    nxrt::fn_register(kFiberEntry, fiber_body);

    const uint32_t a = start(kThreadA, thread_a, 0x7C00100000ull), b = start(kThreadB, thread_b, 0x7C00200000ull);
    REQUIRE(k::thread_join(a, 20000));
    REQUIRE(k::thread_join(b, 20000));

    CHECK_EQ(g.arg.load(), 0x1234u);
    CHECK_EQ(g.sp.load(), 0x7C00310000ull);         // the stack buffer's end, 16-byte aligned
    CHECK(g.own_ctx.load());
    for (int i = 0; i < 3; i++) CHECK(g.same_ctx[i].load());
    CHECK(g.a_tpidr.load() != g.b_tpidr.load());
    CHECK_EQ(g.tpidr[0].load(), g.a_tpidr.load());  // the running thread's pointer, on A
    CHECK_EQ(g.tpidr[1].load(), g.b_tpidr.load());  // and on B
    CHECK_EQ(g.tpidr[2].load(), g.a_tpidr.load());
    CHECK_EQ(g.x19.load(), 0xF1BEu);                // the fiber's register came along
    CHECK_EQ(g.current.load(), kFiber);
    CHECK_EQ(g.a_x19.load(), 0xAAAAu);              // the threads' registers are their own
    CHECK_EQ(g.b_x19.load(), 0xBBBBu);
    CHECK_EQ(g.a_x0.load(), 0u);
    k::kernel_reset();
}

// The catch frames lie on the stack of the fiber that opened them: they leave with it, and come back with it on whatever thread it runs next.
namespace {

constexpr uint64_t kFiber2 = 0x7100200100ull, kFiberEntry2 = 0x7100010030ull, kThreadC = 0x7100010040ull, kThreadD = 0x7100010050ull;

struct Depths {
    std::atomic<int> stage{0};
    std::atomic<size_t> c_in{99}, c_back{99}, c_after{99}, d_in{99}, d_back{99}, d_after{99}, f_first{99}, f_open{99}, f_resumed{99}, f_closed{99};
} dep;

void fiber_try(::Ctx* c, uint64_t) {
    dep.f_open = nxrt::eh::catch_frame_depth();
    switch_to(c, 0);                    // to C, with the try block open
    dep.f_resumed = nxrt::eh::catch_frame_depth();   // on D
}

void fiber_body2(::Ctx* c) {
    dep.f_first = nxrt::eh::catch_frame_depth();
    nx_catch_call(c, fiber_try);
    dep.f_closed = nxrt::eh::catch_frame_depth();
    c->x[0] = 0;
}

void c_try(::Ctx* c, uint64_t) {
    dep.c_in = nxrt::eh::catch_frame_depth();
    switch_to(c, kFiber2);
    dep.c_back = nxrt::eh::catch_frame_depth();
}

void thread_c(::Ctx* c) {
    c->x[0] = kFiber2, c->x[1] = kFiberEntry2, c->x[2] = 0, c->x[3] = 0x7C00300000ull, c->x[4] = 0x10000, c->x[5] = 0;
    hle(c, "_ZN2nn2os15InitializeFiberEPNS0_9FiberTypeEPFS2_PvES3_S3_mi");
    nx_catch_call(c, c_try);
    dep.c_after = nxrt::eh::catch_frame_depth();
    dep.stage = 1;
    while (dep.stage < 2) Sleep(1);
}

void d_inner(::Ctx* c, uint64_t) {
    dep.d_in = nxrt::eh::catch_frame_depth();
    switch_to(c, kFiber2);
    dep.d_back = nxrt::eh::catch_frame_depth();
}
void d_outer(::Ctx* c, uint64_t) { nx_catch_call(c, d_inner); }

void thread_d(::Ctx* c) {
    while (dep.stage < 1) Sleep(1);
    nx_catch_call(c, d_outer);
    dep.d_after = nxrt::eh::catch_frame_depth();
    dep.stage = 2;
}

}  // namespace

NXTEST(catch_frames_go_with_their_fiber) {
    for (int round = 0; round < 20; round++) {
        k::kernel_reset();
        nxrt::fn_clear();
        nxrt::svc_init();
        nxrt::modules_unload_all();
        mem::shutdown();
        mem::init();
        nxrt::config_clear();
        nxrt::install_fiber_hle();
        nxrt::fn_register(kFiberEntry2, fiber_body2);
        dep.stage = 0;

        const uint32_t a = start(kThreadC, thread_c, 0x7C00100000ull), b = start(kThreadD, thread_d, 0x7C00200000ull);
        REQUIRE(k::thread_join(a, 20000));
        REQUIRE(k::thread_join(b, 20000));

        CHECK_EQ(dep.c_in.load(), 1u);
        CHECK_EQ(dep.f_first.load(), 0u);           // the switching thread's try block is not the fiber's
        CHECK_EQ(dep.f_open.load(), 1u);
        CHECK_EQ(dep.c_back.load(), 1u);            // and the fiber's is not the thread's
        CHECK_EQ(dep.c_after.load(), 0u);
        CHECK_EQ(dep.d_in.load(), 2u);
        CHECK_EQ(dep.f_resumed.load(), 1u);         // its own came along to D
        CHECK_EQ(dep.f_closed.load(), 0u);
        CHECK_EQ(dep.d_back.load(), 2u);
        CHECK_EQ(dep.d_after.load(), 0u);
    }
    k::kernel_reset();
}

// The SDK's own record of the current fiber, for a game that has nn::os::GetCurrentFiber built in, and for GetCurrentStackInfo.
namespace {

uint64_t kFiber3 = 0;       // guest memory: the record is written into it
constexpr uint64_t kFiberEntry3 = 0x7100010060ull, kThreadE = 0x7100010070ull;

struct Record {
    uint64_t on_thread = 1, asked = 1, before = 1, in_fiber = 0, after = 1, placeholder = 0;
    uint8_t ready = 9, running = 9, left = 9, gone = 9;
    uint64_t made[5]{};
} rec;

uint8_t state3() { return *reinterpret_cast<uint8_t*>(kFiber3 + 0x20); }

void fiber_body3(::Ctx* c) {
    const uint64_t thread = *reinterpret_cast<uint64_t*>(c->tpidrro + 0x1F8);
    rec.in_fiber = *reinterpret_cast<uint64_t*>(thread + 0x70);
    rec.running = state3();
    switch_to(c, 0);
    c->x[0] = 0;
}

void thread_e(::Ctx* c) {
    c->x[0] = kFiber3, c->x[1] = kFiberEntry3, c->x[2] = 5, c->x[3] = 0x7C00300000ull, c->x[4] = 0x10000, c->x[5] = 0;
    hle(c, "_ZN2nn2os15InitializeFiberEPNS0_9FiberTypeEPFS2_PvES3_S3_mi");
    rec.ready = state3();
    std::memcpy(rec.made, reinterpret_cast<const void*>(kFiber3 + 0x28), sizeof rec.made);
    // before the SDK has put its ThreadType there, the word holds the thread pointer: not ours to write behind
    rec.placeholder = *reinterpret_cast<uint64_t*>(c->tpidrro + 0x1F8) == c->tpidr;
    const uint64_t thread = mem::alloc_kernel(0x1000);
    *reinterpret_cast<uint64_t*>(c->tpidrro + 0x1F8) = thread;
    uint64_t& current = *reinterpret_cast<uint64_t*>(thread + 0x70);
    rec.before = current;
    hle(c, "_ZN2nn2os15GetCurrentFiberEv");
    rec.asked = c->x[0];
    switch_to(c, kFiber3);
    rec.after = current;
    rec.left = state3();
    switch_to(c, kFiber3);              // it returns: finished
    c->x[0] = kFiber3;
    hle(c, "_ZN2nn2os13FinalizeFiberEPNS0_9FiberTypeE");
    rec.gone = state3();
}

}  // namespace

NXTEST(the_sdk_record_names_the_current_fiber) {
    const uint32_t sdk[4] = {0xD53BD068, 0xF940FD08, 0xF9403900, 0xD65F03C0};           // the same in the sdk of a 2020, a 2025 and a Switch 2 game
    CHECK_EQ(nxrt::fiber_record_offset(sdk), 0x70u);
    const uint32_t other[4] = {0xD53BD068, 0xF940FD08, 0xF9403500, 0xD65F03C0}, strange[4] = {0xD53BD068, 0xF940FD28, 0xF9403900, 0xD65F03C0};
    CHECK_EQ(nxrt::fiber_record_offset(other), 0x68u);
    CHECK_EQ(nxrt::fiber_record_offset(strange), 0u);

    k::kernel_reset();
    nxrt::fn_clear();
    nxrt::svc_init();
    nxrt::modules_unload_all();
    mem::shutdown();
    mem::init();
    nxrt::config_clear();
    kFiber3 = mem::alloc_kernel(0x1000);
    REQUIRE(kFiber3 != 0);
    nxrt::install_fiber_hle();
    nxrt::fiber_record_use(0x70);
    nxrt::fn_register(kFiberEntry3, fiber_body3);
    const uint32_t e = start(kThreadE, thread_e, 0x7C00100000ull);
    REQUIRE(k::thread_join(e, 20000));

    CHECK(rec.placeholder);
    CHECK_EQ(rec.ready, 1);
    CHECK_EQ(rec.made[0], kFiberEntry3);
    CHECK_EQ(rec.made[1], 5u);
    CHECK_EQ(rec.made[2], 0x7C00300000ull);
    CHECK_EQ(rec.made[3], 0x7C00300000ull);
    CHECK_EQ(rec.made[4], 0x10000u);
    CHECK_EQ(rec.before, 0u);
    CHECK_EQ(rec.asked, 0u);            // a thread's own context is no fiber
    CHECK_EQ(rec.in_fiber, kFiber3);
    CHECK_EQ(rec.running, 2);
    CHECK_EQ(rec.after, 0u);
    CHECK_EQ(rec.left, 1);
    CHECK_EQ(rec.gone, 0);
    k::kernel_reset();
}

#ifndef _WIN32
// Fibers that come and go all the time use their host stacks again (win_compat_fiber.cpp), on two threads at once.
namespace {
constexpr uint64_t kFiberEntry4 = 0x7100010040ull, kThreadF = 0x7100010050ull;
std::atomic<uint64_t> g_churned{0};
std::atomic<uint64_t> g_stacks_seen{0};
void fiber_body4(::Ctx* c) {
    volatile char big[200000];
    for (size_t i = 0; i < sizeof big; i += 4096) big[i] = 1;
    g_churned += static_cast<uint64_t>(big[0]);
    static std::mutex mu;
    static std::set<uintptr_t> tops;
    std::lock_guard<std::mutex> lk(mu);
    tops.insert(reinterpret_cast<uintptr_t>(__builtin_frame_address(0)) >> 20);
    g_stacks_seen = tops.size();
    (void)c;
}
void thread_f(::Ctx* c) {
    const uint64_t fiber = mem::alloc_kernel(0x1000);
    for (int i = 0; i < 1500; ++i) {
        const uint64_t args[] = {fiber, kFiberEntry4, 0, 0x7C00400000ull, 0x10000, 0};
        for (int r = 0; r < 6; ++r) c->x[r] = args[r];
        hle(c, "_ZN2nn2os15InitializeFiberEPNS0_9FiberTypeEPFS2_PvES3_S3_mi");
        switch_to(c, fiber);
        c->x[0] = fiber;
        hle(c, "_ZN2nn2os13FinalizeFiberEPNS0_9FiberTypeE");
    }
}
}  // namespace

NXTEST(finished_fibers_leave_their_stacks_to_new_ones) {
    k::kernel_reset();
    nxrt::fn_clear();
    nxrt::svc_init();
    nxrt::modules_unload_all();
    mem::shutdown();
    mem::init();
    nxrt::config_clear();
    nxrt::install_fiber_hle();
    nxrt::fiber_record_use(0);
    nxrt::fn_register(kFiberEntry4, fiber_body4);
    const uint32_t a = start(kThreadF, thread_f, 0x7C00100000ull), b = start(kThreadF, thread_f, 0x7C00200000ull);
    REQUIRE(k::thread_join(a, 20000));
    REQUIRE(k::thread_join(b, 20000));
    CHECK_EQ(g_churned.load(), 3000u);
    CHECK(g_stacks_seen.load() <= 12u);
    k::kernel_reset();
}
#endif
