// SPDX-License-Identifier: GPL-3.0-or-later
// Settings of the engine's picture that a player may want to change: how far away things keep their detail, and three effects. A port gives
// a list of places in its main (Place) and lists the same addresses as `inline` in its sites file. All settings apply live; they are in
// the game's own section of nxrt.ini, and rows() has them for the settings menu.
//
//   view_distance = false    the game's own distances; true: detail_distance (1 to 5, default 2) times as far
//   depth_of_field = false   without the blur in front of and behind what the camera looks at
//   motion_blur = false      without the blur of what moves, and of the picture when the camera turns
//   outlines = false         without the dark lines around characters
//
// The two blurs are parts of the picture that the game takes down when a scene does not ask for them (its update of the picture's parts,
// once a frame). The answer "no" is given there, so nothing after it runs on half of the effect.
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

namespace nxrt::monolith::picture {

enum class Kind : uint8_t {
    Squared0,       // s0 = a squared distance, about to be compared
    Squared1,       // s1 = the same
    Sum10,          // about to add s1 and s0 to a squared distance (where the comparison is repeated or uses a stored copy)
    Sum21,          // the same with s2 and s1
    Area0,          // s0 = the part of the screen that a model covers, about to be used to pick its detail, or to decide if its textures are loaded
    BlurX8,         // w8 = motion blur is wanted
    FieldX9,        // w9 = depth of field is wanted
    OutlineS0,      // s0 = the width of an outline, about to be stored for its shader; without a width it lies inside the model
};
struct Place {
    uint32_t at;
    Kind kind;
};

struct Settings {
    float farther = 1.0f;
    bool field = true, blur = true, outlines = true;
};
inline const char* g_section = "";

inline Settings read_settings(const char* section) {
    Settings s;
    if (nxrt::config_get_bool(section, "view_distance", true)) {
        const double v = nxrt::config_get_double(section, "detail_distance", 2.0);
        s.farther = std::isfinite(v) ? static_cast<float>(std::clamp(v, 1.0, 5.0)) : 1.0f;
    }
    s.field = nxrt::config_get_bool(section, "depth_of_field", true);
    s.blur = nxrt::config_get_bool(section, "motion_blur", true);
    s.outlines = nxrt::config_get_bool(section, "outlines", true);
    return s;
}

// Read again when a setting has changed: the hooks run thousands of times per frame, on several threads.
struct Shared {
    std::atomic<uint64_t> gen{~0ull};
    std::atomic<float> farther{1.0f};
    std::atomic<bool> field{true}, blur{true}, outlines{true};
};
inline Shared g_shared;
inline const Shared& settings() {
    const uint64_t gen = nxrt::config_generation();
    if (g_shared.gen.load(std::memory_order_acquire) != gen) {
        const Settings s = read_settings(g_section);
        g_shared.farther.store(s.farther, std::memory_order_relaxed);
        g_shared.field.store(s.field, std::memory_order_relaxed);
        g_shared.blur.store(s.blur, std::memory_order_relaxed);
        g_shared.outlines.store(s.outlines, std::memory_order_relaxed);
        g_shared.gen.store(gen, std::memory_order_release);
    }
    return g_shared;
}

template <Kind K> void at_place(::Ctx* c, uint64_t, void*) {
    const Shared& s = settings();
    if constexpr (K == Kind::BlurX8) {
        if (!s.blur.load(std::memory_order_relaxed)) c->x[8] = 0;
    } else if constexpr (K == Kind::FieldX9) {
        if (!s.field.load(std::memory_order_relaxed)) c->x[9] = 0;
    } else if constexpr (K == Kind::OutlineS0) {
        if (!s.outlines.load(std::memory_order_relaxed)) c->v[0].f[0] = 0.0f;
    } else {
        const float f = s.farther.load(std::memory_order_relaxed);
        if (f == 1.0f) return;
        if constexpr (K == Kind::Squared0) c->v[0].f[0] /= f * f;
        else if constexpr (K == Kind::Squared1) c->v[1].f[0] /= f * f;
        else if constexpr (K == Kind::Sum10) c->v[1].f[0] /= f * f, c->v[0].f[0] /= f * f;
        else if constexpr (K == Kind::Sum21) c->v[2].f[0] /= f * f, c->v[1].f[0] /= f * f;
        else {                                  // twice as near is four times the area; 16 screens is as large as it needs to get
            float& area = c->v[0].f[0];
            if (area < 16.0f) area = std::min(area * f * f, 16.0f);
        }
    }
}

inline nxrt::InlineHookFn hook_of(Kind k) {
    switch (k) {
        case Kind::Squared0: return at_place<Kind::Squared0>;
        case Kind::Squared1: return at_place<Kind::Squared1>;
        case Kind::Sum10: return at_place<Kind::Sum10>;
        case Kind::Sum21: return at_place<Kind::Sum21>;
        case Kind::Area0: return at_place<Kind::Area0>;
        case Kind::BlurX8: return at_place<Kind::BlurX8>;
        case Kind::FieldX9: return at_place<Kind::FieldX9>;
        case Kind::OutlineS0: return at_place<Kind::OutlineS0>;
    }
    return nullptr;
}

// `section` must outlive the game (a literal).
template <size_t N> void install(uint64_t main_base, const char* section, const Place (&places)[N]) {
    g_section = section;
    for (const Place& p : places) nxrt::hook_add_inline(main_base + p.at, hook_of(p.kind));
}

// ---- the settings menu's rows ---------------------------------------------------------------------------------------------------------
struct Rows {
    nxrt::play::GameToggle toggles[4];
    nxrt::play::GameChoice choices[1];
};
inline constexpr nxrt::play::GameChoiceOption kDetail[] = {{"2", "2 倍", "2x"}, {"3", "3 倍", "3x"}, {"4", "4 倍", "4x"}, {"1.5", "1.5 倍", "1.5x"}};

// The outlines come last: a game without them passes one toggle less on.
constexpr Rows rows(const char* section) {
    return {
        {{.id = "monolith_view_distance", .section = section, .key = "view_distance", .default_val = true,
          .label_zh = "更远的视距", .label_en = "Longer view distance",
          .desc_zh = "角色、敌人和场景在更远处保持细节，减少突然出现的物体。关闭则使用游戏原本的距离。实时生效。",
          .desc_en = "Characters, enemies and scenery keep their detail farther away, so less pops in. Off: the game's own distances. Applies live.",
          .experimental = false},
         {.id = "monolith_depth_of_field", .section = section, .key = "depth_of_field", .default_val = true,
          .label_zh = "景深", .label_en = "Depth of field",
          .desc_zh = "镜头焦点前后的模糊。关闭后画面整体清晰，过场动画也一样。实时生效。",
          .desc_en = "The blur in front of and behind what the camera looks at. Off: everything stays sharp, in cutscenes too. Applies live.",
          .experimental = false},
         {.id = "monolith_motion_blur", .section = section, .key = "motion_blur", .default_val = true,
          .label_zh = "动态模糊", .label_en = "Motion blur",
          .desc_zh = "移动的物体和转动镜头时的模糊。实时生效。",
          .desc_en = "The blur of things that move, and of the picture when the camera turns. Applies live.",
          .experimental = false},
         {.id = "monolith_outlines", .section = section, .key = "outlines", .default_val = true,
          .label_zh = "角色描边", .label_en = "Character outlines",
          .desc_zh = "角色周围的深色线条。实时生效。",
          .desc_en = "The dark lines around characters. Applies live.",
          .experimental = false}},
        {{.id = "monolith_detail_distance", .section = section, .key = "detail_distance", .parent_key = "view_distance",
          .label_zh = "细节距离", .label_en = "Detail distance",
          .desc_zh = "保持细节的距离是游戏原本的几倍。数值越大，显卡和处理器的负担越重。实时生效。",
          .desc_en = "How many times farther than in the original things keep their detail. Higher costs more graphics card and processor time. Applies live.",
          .options = kDetail, .option_count = 4}},
    };
}

}  // namespace nxrt::monolith::picture
