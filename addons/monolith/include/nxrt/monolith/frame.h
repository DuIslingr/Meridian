// SPDX-License-Identifier: GPL-3.0-or-later
// Three places of the engine's main loop that the settings menu and the processor load depend on. All Xenoblade games have them; a port
// names their addresses in its main and lists them in its sites file (entryhook: frame_wait, gpu_load; inline: the others).
//
//   frame_wait   once per loop: waits until a frame's time has passed since the last one. After it the game reads its input and steps, so
//                play mode's frame tick goes there: with a low latency mode on, it holds the frame until the earlier ones are far enough
//                along and tells the driver (Anti-Lag, Reflex) that the input is read now.
//   gpu_load     "GPU load in percent" (s0). The game's dynamic resolution asks it once a frame and drops the 3D scene's size above 94. The
//                number comes from the console's timestamp reports, which are stamped when the render thread reaches them, so any stall counts
//                as a slow GPU. With [play] dynamic_resolution off (the menu's default) the answer is 0: the scene keeps its size.
//   job_wait     waiting for the job system with nothing but a yield between two looks (the `bl` to that yield): a whole core for the main
//                thread, and atomic operations on the queue the workers take their jobs from. Short pauses at first, then short sleeps.
//   wait_pass    one pass of frame_wait, where s0 = the refresh period, x22 = the interval's address and s8 = the time that has passed:
//                most of what is left is slept there; the last half millisecond is still asked, so the frame ends where it did.
// 0 leaves a place out. NXRT_BUSY_WAITS=1 leaves the waits as they were.
#pragma once
#include <cstdint>
#include <cstdlib>
#ifdef __linux__
#include <ctime>
#include <sys/prctl.h>
#endif

#include "nxrt/abi.h"
#include "nxrt/config.h"
#include "nxrt/hooks.h"
#include "nxrt/play.h"

namespace nxrt::monolith::frame {

struct Places {
    uint32_t frame_wait = 0;
    uint32_t gpu_load = 0;
    uint32_t job_wait[2] = {};
    uint32_t wait_pass = 0;
};

// How long the frame wait may sleep, in seconds: `elapsed` of `periods` x `period` has passed.
constexpr float sleep_time(float period, float periods, float elapsed) {
    if (!(elapsed >= 0.0f) || !(period > 0.0f) || !(periods > 0.0f)) return 0.0f;   // false for a NaN as well
    const float left = period * periods * 0.997f - elapsed - 0.0005f;
    return left > 0.0f && left <= 0.034f ? left : 0.0f;                               // two frames of 60 at the most
}

inline int on_frame_wait(::Ctx* c, uint64_t addr, void*) {
    static thread_local bool inside = false;
    if (inside) return 0;     // the call below: run the game's own wait
    inside = true;
    call_indirect(c, addr);
    inside = false;
    nxrt::play::frame_boundary_tick();
    return 1;
}

inline int on_gpu_load(::Ctx* c, uint64_t, void*) {
    if (nxrt::config_get_bool("play", "dynamic_resolution", false)) return 0;   // read each frame: the setting is live
    c->v[0].d[0] = 0;
    c->v[0].d[1] = 0;
    return 1;
}

#ifdef __linux__        // Windows' sleeps are too coarse for these
inline void sleep_ns(uint64_t ns) {
    static thread_local const int slack = prctl(PR_SET_TIMERSLACK, 1000UL, 0, 0, 0);     // else Linux adds up to 50 us to every sleep
    (void)slack;
    timespec t{static_cast<time_t>(ns / 1'000'000'000), static_cast<long>(ns % 1'000'000'000)};
    clock_nanosleep(CLOCK_MONOTONIC, 0, &t, nullptr);
}
inline uint64_t now_ns() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<uint64_t>(t.tv_sec) * 1'000'000'000 + static_cast<uint64_t>(t.tv_nsec);
}
inline void on_wait_pass(::Ctx* c, uint64_t, void*) {
    const float periods = static_cast<float>(*reinterpret_cast<const int32_t*>(static_cast<uintptr_t>(c->x[22])));
    if (const float s = sleep_time(c->v[0].f[0], periods, c->v[8].f[0]); s > 0.0f) sleep_ns(static_cast<uint64_t>(s * 1e9f));
}
inline void on_job_wait(::Ctx*, uint64_t, void*) {
    static thread_local uint64_t began = 0, last = 0;
    const uint64_t now = now_ns();
    if (now - last > 20'000) began = now;       // the pass before was long ago: a new wait
    if (now - began >= 50'000) sleep_ns(10'000);
    else for (int i = 0; i < 16; ++i) __builtin_ia32_pause();
    last = now_ns();
}
#endif

inline void install(uint64_t main_base, const Places& p) {
    if (p.frame_wait) nxrt::hook_add_entry(main_base + p.frame_wait, on_frame_wait);
    if (p.gpu_load) nxrt::hook_add_entry(main_base + p.gpu_load, on_gpu_load);
#ifdef __linux__
    if (std::getenv("NXRT_BUSY_WAITS")) return;
    if (p.wait_pass) nxrt::hook_add_inline(main_base + p.wait_pass, on_wait_pass);
    for (const uint32_t at : p.job_wait)
        if (at) nxrt::hook_add_inline(main_base + at, on_job_wait);
#endif
}

}  // namespace nxrt::monolith::frame
