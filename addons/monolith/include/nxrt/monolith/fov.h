// SPDX-License-Identifier: GPL-3.0-or-later
// [<game>] field_of_view: how much more of the scene the camera shows while the player steers it (1 = as in the original, 1.5 = half as much
// again to each side). Applies live.
//
// A port lists the places where the player's camera hands on its angle: s0 = the whole vertical angle in degrees, about to be stored where the
// game reads it for this frame. The camera's own angle, from which the next frame's follows, is another field and stays the game's. The picture
// and what counts as visible both follow from the stored one. Cutscenes have cameras of their own and are left alone.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "nxrt/abi.h"
#include "nxrt/config.h"
#include "nxrt/hooks.h"
#include "nxrt/play_defaults.h"

namespace nxrt::monolith::fov {

inline constexpr double kMost = 2.0;            // times as wide
inline constexpr float kWidest = 110.0f;        // degrees; beyond it the edges are only stretched

inline float factor_of(double v) { return std::isfinite(v) ? static_cast<float>(std::clamp(v, 1.0, kMost)) : 1.0f; }

// The width of the picture goes with the tangent of half the angle, so a zoomed-in view widens by the same part as the normal one.
inline float widened(float degrees, float factor) {
    if (factor == 1.0f || !(degrees > 0.0f && degrees < kWidest)) return degrees;
    constexpr float kHalf = 3.14159265f / 360.0f;
    return std::min(std::atan(std::tan(degrees * kHalf) * factor) / kHalf, kWidest);
}

inline const char* g_section = "";
inline std::atomic<uint64_t> g_gen{~0ull};
inline std::atomic<float> g_factor{1.0f};

inline float factor() {
    const uint64_t gen = nxrt::config_generation();
    if (g_gen.load(std::memory_order_acquire) != gen) {
        g_factor.store(factor_of(nxrt::config_get_double(g_section, "field_of_view", 1.0)), std::memory_order_relaxed);
        g_gen.store(gen, std::memory_order_release);
    }
    return g_factor.load(std::memory_order_relaxed);
}

inline void at_place(::Ctx* c, uint64_t, void*) { c->v[0].f[0] = widened(c->v[0].f[0], factor()); }

// `section` must outlive the game (a literal).
template <size_t N> void install(uint64_t main_base, const char* section, const uint32_t (&places)[N]) {
    g_section = section;
    for (const uint32_t at : places) nxrt::hook_add_inline(main_base + at, at_place);
}

inline constexpr nxrt::play::GameChoiceOption kWider[] = {
    {"1", "原版", "Original"}, {"1.1", "1.1 倍", "1.1x"}, {"1.2", "1.2 倍", "1.2x"}, {"1.35", "1.35 倍", "1.35x"}, {"1.5", "1.5 倍", "1.5x"}, {"1.75", "1.75 倍", "1.75x"}};
constexpr nxrt::play::GameChoice row(const char* section) {
    return {.id = "monolith_field_of_view", .section = section, .key = "field_of_view", .label_zh = "视野", .label_en = "Field of view",
            .desc_zh = "游戏中镜头能看到的范围是原本的几倍。范围越大，看到的场景越多，角色显得越小，显卡和处理器的负担也越重。过场动画不受影响。实时生效。",
            .desc_en = "How much more the camera shows while you play. Wider shows more of the world with smaller characters, and costs more graphics card and "
                       "processor time. Cutscenes keep their own view. Applies live.",
            .options = kWider, .option_count = 6};
}

}  // namespace nxrt::monolith::fov
