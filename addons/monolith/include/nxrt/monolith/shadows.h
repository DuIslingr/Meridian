// SPDX-License-Identifier: GPL-3.0-or-later
// [<game>] shadow_resolution: how many times wider and higher than in the game the sun's shadow maps are. Read once, when the game lays out the
// memory of its render targets, so a change applies the next time it starts. 1 (the default) places no hooks.
//
//   memory   where the layout asks for the memory of one map: the size is in the registers `reg` and, if it is not 0, `reg2`. All offsets and
//            the size of the pool follow from it.
//   size     once per frame and distance: `reg` = the size the scene asks for. When it differs from the map's, the game makes the maps anew;
//            everything that draws or reads them takes the size from there.
// A size the game does not use there (0, or above `most`, its largest map) is left alone.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "nxrt/abi.h"
#include "nxrt/config.h"
#include "nxrt/hooks.h"
#include "nxrt/log.h"
#include "nxrt/play_defaults.h"

namespace nxrt::monolith::shadows {

struct Place {
    uint32_t at;
    uint8_t reg, reg2;
    bool memory;
};
inline constexpr uint32_t kSmallest = 256;      // smaller maps in the same layout are masks

inline float g_factor = 1.0f;
inline uint32_t g_most = 2048;

// Steps of a half: a size stays a multiple of 128. Not a number: 1.
inline float factor_of(double v, double top) { return std::isfinite(v) ? static_cast<float>(std::floor(std::clamp(v, 1.0, top) * 2) / 2) : 1.0f; }
inline uint32_t scaled(uint32_t size, float factor, uint32_t most) {
    return size >= kSmallest && size <= most ? static_cast<uint32_t>(static_cast<float>(size) * factor) : size;
}

inline void at_place(::Ctx* c, uint64_t, void* place) {
    const Place& p = *static_cast<const Place*>(place);
    c->x[p.reg] = scaled(static_cast<uint32_t>(c->x[p.reg]), g_factor, g_most);
    if (p.reg2) c->x[p.reg2] = scaled(static_cast<uint32_t>(c->x[p.reg2]), g_factor, g_most);
}

// `places` must stay where it is.
template <size_t N> void install(uint64_t main_base, const char* section, const Place (&places)[N], uint32_t most, double top) {
    g_factor = factor_of(nxrt::config_get_double(section, "shadow_resolution", 1.0), top);
    g_most = most;
    if (g_factor == 1.0f) return;
    for (const Place& p : places) nxrt::hook_add_inline(main_base + p.at, at_place, const_cast<Place*>(&p));
    NXLOG_I(section, "shadow maps: %.1f times the game's size", static_cast<double>(g_factor));
}

inline constexpr nxrt::play::GameChoiceOption kSizes[] = {{"1", "原版", "Original"}, {"1.5", "1.5 倍", "1.5x"}, {"2", "2 倍", "2x"}, {"3", "3 倍", "3x"}};
// `count`: how many of kSizes the game has the memory for.
constexpr nxrt::play::GameChoice row(const char* section, unsigned count, const char* zh, const char* en) {
    return {.id = "monolith_shadow_resolution", .section = section, .key = "shadow_resolution", .label_zh = "阴影分辨率", .label_en = "Shadow resolution",
            .desc_zh = zh, .desc_en = en, .options = kSizes, .option_count = count};
}

}  // namespace nxrt::monolith::shadows
