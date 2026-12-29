// SPDX-License-Identifier: GPL-3.0-or-later
// Frame rates above 60 for games that move by the time that passed: the rate to run at, and the few steps that count frames instead.
// The settings menu's frame limit picks the rate while the game runs: 90, 120 or none give 90 or 120 frames; "automatic" and everything up to
// 60 leave the game at its 60. [play] max_fps (game::Info::max_fps) is the highest rate.
#pragma once
#include <atomic>
#include <cmath>

#include "nxrt/config.h"
#include "nxrt/game.h"
#include "nxrt/log.h"
#include "nxrt/play.h"
#include "nxrt/services_api.h"

namespace nxrt::monolith::frame_rate {

// `limit`: 0 = none, below 0 = automatic.
constexpr int rate_for_limit(int limit, int top) {
    if (top < 90 || limit < 0 || (limit > 0 && limit <= 60)) return 60;
    return top < 120 || (limit > 0 && limit <= 90) ? 90 : 120;
}
inline int wanted() {
    static const int top = static_cast<int>(nxrt::config_get_int("play", "max_fps", nxrt::game::info().max_fps));
    return rate_for_limit(nxrt::play::display().fps_cap, top);
}

inline std::atomic<int> g_rate{60};
inline void set(const char* tag, int rate) {
    if (rate == g_rate.exchange(rate, std::memory_order_relaxed)) return;
    nxrt::set_present_interval_hz(rate);
    nxrt::services::viapi::set_display_vsync_hz(rate);
    NXLOG_I(tag, "game rate -> %d fps", rate);
}

// Below, `frames` = how long this frame took in frames of 1/60 s. At 60 fps and below everything is as in the game.
constexpr float part_of_60(float frames) { return frames > 0.0f && frames < 0.97f ? frames : 1.0f; }    // 1 for a NaN as well

// A value that goes `part` of the way to its goal in every frame.
inline float ease(float part, float frames) {
    const float r = part_of_60(frames);
    return r == 1.0f ? part : 1.0f - std::pow(1.0f - part, r);
}

// A change that lasts for some time: `part` = 1 / what is left of it, the part to go in this frame, and `step` = this frame, in the unit in which
// the rest is counted. The engine's lights use the part as it is, which is right for a step of 1 (30 fps) only: at 60 and above they jump and
// then creep. Its other changes multiply the two, as here.
inline float part_of_rest(float part, float step) { return part > 0.0f && part < 1.0f && step > 0.0f && step < 1.0f ? part * step : part; }

// For counters that are to count frames of 1/60 s: true in the frames that count.
struct Tick {
    float sum = 0.0f;
    bool next(float frames) {
        const float r = part_of_60(frames);
        if (r == 1.0f) { sum = 0.0f; return true; }
        sum += r;
        if (sum < 0.999f) return false;
        sum = sum > 1.0f ? sum - 1.0f : 0.0f;
        return true;
    }
};

}  // namespace nxrt::monolith::frame_rate
