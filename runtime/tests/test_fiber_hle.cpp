// SPDX-License-Identifier: GPL-3.0-or-later
// nn::os fibers (src/core/fiber_hle.cpp): a fiber runs on its own registers, also on another thread than the one that made it or last ran it.
#ifdef _WIN32
#include <windows.h>
#else
#include "nxrt/win_compat.h"
#endif

#include <atomic>
#include <cstdint>

#include "nxrt/abi.h"
#include "nxrt/config.h"
#include "nxrt/dispatch.h"
#include "nxrt/eh.h"
#include "nxrt/kernel.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include "nxrt/svc.h"
#include "test_framework.h"

namespace nxrt { void install_fiber_hle(); }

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
