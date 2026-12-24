// SPDX-License-Identifier: GPL-3.0-or-later
// What the start-up has done so far, for the splash's loading bar. The code that does the work counts it here; the overlay only reads.
// The bar moves when work is finished and stands still when it is not, so a start-up that hangs shows the stage it hangs in.
#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>

namespace nxrt::boot {

struct Counts {
    uint64_t shaders_done = 0, shaders_total = 0;   // translated shaders read ahead (total 0: no read-ahead)
    uint64_t modules_done = 0, modules_total = 0;   // the game's own modules mapped and registered
    bool guest_running = false;                     // the game's code was entered
    double guest_s = 0;                             // for how long
    uint64_t frames = 0, frames_wanted = 1;         // frames the game presented, and how many end the splash
    uint64_t pipelines = 0;                         // pipelines built so far
};

struct View {
    float fraction = 0;   // 0..1
    std::string label;
};

inline float part(uint64_t done, uint64_t total) {
    return total ? static_cast<float>(std::min(done, total)) / static_cast<float>(total) : 1.0f;
}

inline View view(const Counts& c) {
    const float shaders = part(c.shaders_done, c.shaders_total);
    const float modules = c.modules_total ? part(c.modules_done, c.modules_total) : (c.guest_running ? 1.0f : 0.0f);
    const float frames = part(c.frames, std::max<uint64_t>(1, c.frames_wanted));
    View v;
    v.fraction = 0.30f * shaders + 0.15f * modules + (c.guest_running ? 0.05f : 0.0f) + 0.50f * frames;
    const auto u = [](uint64_t x) { return static_cast<unsigned long long>(x); };
    char b[128];
    if (c.frames > 0)
        std::snprintf(b, sizeof b, "Drawing the first frames: %llu / %llu, %llu pipelines built", u(std::min(c.frames, c.frames_wanted)),
                      u(c.frames_wanted), u(c.pipelines));
    else if (c.guest_running && c.guest_s >= 5.0) std::snprintf(b, sizeof b, "Waiting for the game's first frame (%.0f s)", c.guest_s);
    else if (c.guest_running) std::snprintf(b, sizeof b, "Waiting for the game's first frame");
    else if (c.modules_total && c.modules_done >= c.modules_total) std::snprintf(b, sizeof b, "Linking the game code");
    else if (c.modules_total) std::snprintf(b, sizeof b, "Loading the game code: %llu / %llu", u(c.modules_done), u(c.modules_total));
    else if (shaders < 1.0f) std::snprintf(b, sizeof b, "Loading shaders: %llu / %llu", u(c.shaders_done), u(c.shaders_total));
    else std::snprintf(b, sizeof b, "Starting");
    v.label = b;
    return v;
}

// ---- the live counts ----
inline std::atomic<uint64_t> g_shaders_done{0}, g_shaders_total{0}, g_modules_done{0}, g_modules_total{0};
inline std::atomic<int64_t> g_guest_ns{0};

inline int64_t now_ns() { return std::chrono::steady_clock::now().time_since_epoch().count(); }
inline void guest_entered() { g_guest_ns.store(now_ns(), std::memory_order_release); }

inline Counts counts() {
    Counts c;
    c.shaders_done = g_shaders_done.load(std::memory_order_relaxed);
    c.shaders_total = g_shaders_total.load(std::memory_order_relaxed);
    c.modules_done = g_modules_done.load(std::memory_order_relaxed);
    c.modules_total = g_modules_total.load(std::memory_order_relaxed);
    const int64_t t = g_guest_ns.load(std::memory_order_acquire);
    c.guest_running = t != 0;
    if (t) c.guest_s = std::chrono::duration<double>(std::chrono::steady_clock::duration(now_ns() - t)).count();
    return c;
}

}  // namespace nxrt::boot
