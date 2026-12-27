// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/fast_start.h"

#include <algorithm>
#include <chrono>

#include "nxrt/config.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"

namespace nxrt::fast_start {
namespace {
constexpr uint64_t kFromPresent = 60;      // the start-up loading (and its longest stall) is before this frame
constexpr int64_t kMaxMs = 60000;
enum : int { kWaiting, kRunning, kOver };
std::atomic<int> g_state{kWaiting};
std::atomic<unsigned> g_speed{1};
std::atomic<int64_t> g_since_ms{0};
Warp g_warp;

int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
void change_clock(unsigned speed) { g_warp.set_speed(kernel::raw_system_tick(), speed, kernel::tick_hz() / 20); }   // 50 ms ahead
}  // namespace

unsigned speed() { return g_speed.load(std::memory_order_relaxed); }
uint64_t warp_tick(uint64_t raw) { return g_warp.apply(raw); }

void on_present(uint64_t presents) {
    const int st = g_state.load(std::memory_order_relaxed);
    if (st == kOver) return;
    if (st == kRunning) {
        if (now_ms() - g_since_ms.load(std::memory_order_relaxed) > kMaxMs) end("a minute has passed");
        return;
    }
    if (presents < kFromPresent) return;
    static const unsigned want = static_cast<unsigned>(std::clamp<int64_t>(config_get_int("boot", "fast_start", 1), 1, 4));
    int expected = kWaiting;
    if (want == 1) { g_state.compare_exchange_strong(expected, kOver); return; }
    g_since_ms.store(now_ms(), std::memory_order_relaxed);
    if (!g_state.compare_exchange_strong(expected, kRunning)) return;
    change_clock(want);
    g_speed.store(want, std::memory_order_relaxed);
    if (g_state.load() == kOver) {         // ended in between
        g_speed.store(1, std::memory_order_relaxed);
        change_clock(1);
    }
    NXLOG_I("boot", "fast start: the opening screens run %u times faster", want);
}

void end(const char* why) {
    const int st = g_state.exchange(kOver);
    if (st != kRunning) return;
    g_speed.store(1, std::memory_order_relaxed);
    change_clock(1);
    NXLOG_I("boot", "fast start: back to normal speed after %.1f s (%s)", static_cast<double>(now_ms() - g_since_ms.load()) / 1000.0, why);
}

}  // namespace nxrt::fast_start
