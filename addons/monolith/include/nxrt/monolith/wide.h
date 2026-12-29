// SPDX-License-Identifier: GPL-3.0-or-later
// [<game>] picture_shape: a wider view than 16:9 (off, auto = the window's shape, 21:9, 32:9, or any other w:h). Applies live.
//
// The game goes on drawing into its 16:9 picture. Its camera takes in more to the sides, so that everything in that picture is too narrow by
// k = (16/9) / shape, and the present pass shows the picture in the wider shape (nvn::set_picture_aspect), where things have their own shape
// again. The menus and what is written over the scene are made narrower by the same k, which puts them into a 16:9 area in the middle; what is
// attached to a place in the scene follows it there, because the scene is narrower by k too. While a film plays everything is 16:9.
//
// The detail across is that of the game's picture, spread over more width: a higher output resolution makes up for it.
//
// The engine builds the UI in one way in all of its games, and a port says where (Places):
//   * a piece is a 1 x 1 square with a matrix, of which the game writes two rows for the shader: x = row[0] u + row[1] v + row[3]
//   * tilted pieces and those in the scene go through one of a few cameras, which the game sets up once a frame
//   * a mask is drawn into a texture of its own size, and has the way back from the screen to itself
// Pieces across the whole width (fades, the dark behind a menu, bars) stay as wide as the picture, unless they are a picture of their own.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#include "nxrt/abi.h"
#include "nxrt/config.h"
#include "nxrt/hooks.h"
#include "nxrt/log.h"
#include "nxrt/nvn_backend.h"
#include "nxrt/platform.h"
#include "nxrt/play_defaults.h"

namespace nxrt::monolith::wide {

inline constexpr double kNormal = 16.0 / 9.0, kWidest = 32.0 / 9.0;

// 0: 16:9 as in the original.
inline double shape_of(const std::string& setting, int window_w, int window_h) {
    double a = 0;
    if (setting == "auto") {
        if (window_w > 0 && window_h > 0) a = static_cast<double>(window_w) / window_h;
    } else {
        char* end = nullptr;
        a = std::strtod(setting.c_str(), &end);
        if (end && *end == ':') a /= std::strtod(end + 1, nullptr);
        if (setting == "21:9") a = 43.0 / 18.0;              // what screens sold as 21:9 have (3440 x 1440)
    }
    if (!std::isfinite(a) || a < kNormal * 1.01) return 0;
    return std::min(a, kWidest);
}

inline const char* g_section = "";
inline std::atomic<float> g_narrower{1.0f};                   // k
inline float narrower() { return g_narrower.load(std::memory_order_relaxed); }

inline void set_shape(double a) {
    const float k = a > 0 ? static_cast<float>(kNormal / a) : 1.0f;
    if (g_narrower.exchange(k, std::memory_order_relaxed) == k) return;
    nxrt::nvn::set_picture_aspect(a);
    if (a > 0) NXLOG_I("wide", "the picture is shown in %.3f:1", a);
    else NXLOG_I("wide", "the picture is shown in 16:9");
}

// Once a frame, from the thread that sets up the UI's cameras.
inline void update() {
    static uint64_t gen = ~0ull;
    static std::string setting;
    if (const uint64_t now = nxrt::config_generation(); now != gen) {
        gen = now;
        setting = nxrt::config_get_str(g_section, "picture_shape", "off");
    }
    double a = 0;
    if (setting != "off" && !nxrt::nvn::film_playing()) {
        int w = 0, h = 0;
        if (setting == "auto") nxrt::platform::pixel_size(&w, &h);
        a = shape_of(setting, w, h);
    }
    set_shape(a);
}

struct Row {
    uint32_t at;                    // the instruction after row[3] was written, where the matrix was brought from the UI's units to the screen's
    uint8_t row;                    // the register with the row's address
    uint8_t piece = 31;             // the register with the piece (31: not known there)
};
struct Places {
    uint32_t camera;                // the renderer's camera has worked out its width / height, in this vector register
    uint8_t camera_reg;
    uint32_t culling;               // about to multiply s0 (the tangent of half the angle) by the shape, for the sides of what counts as visible
    uint32_t ui_cameras;            // the UI's cameras are set up, not handed to the GPU yet; x19 = the UI
    const uint16_t* matrices;       // where in it the matrices are (columns; the first number of each is for x)
    size_t matrix_count;
    uint32_t tilted_camera;         // one more, for tilted menus, about to be handed over: a matrix at x29 - 0x70. 0: the game has none
    const Row* rows;
    size_t row_count;
    uint16_t picture_file;          // piece + this: its file ("LAHD"), or null
    uint32_t clip;                  // the part of the screen that a mask covers has been stored in pixels: x y w h
    uint8_t clip_piece;             // the register with the piece
    uint16_t clip_at;               // piece + this
    float (*screen_width)(const ::Ctx*);   // the width those pixels count from
    uint32_t mask;                  // the way from the screen to the mask is stored at x0 + mask_at
    uint16_t mask_at;
    uint32_t save_picture = 0;      // the picture in a save is about to be drawn; x2 = scale x y, offset x y in the scene. 0: none known
};
inline Places g_places{};

template <typename T> T* at_address(uint64_t a) { return reinterpret_cast<T*>(static_cast<uintptr_t>(a)); }
template <typename T> T read(uint64_t a) {
    T v;
    std::memcpy(&v, at_address<const void>(a), sizeof v);
    return v;
}

inline void at_camera(::Ctx* c, uint64_t, void*) {
    float& a = c->v[g_places.camera_reg].f[0];
    if (std::fabs(a - static_cast<float>(kNormal)) < 0.02f) a /= narrower();          // not a shadow map or a mirror
}
inline void at_culling(::Ctx* c, uint64_t, void*) { c->v[0].f[0] /= narrower(); }

inline void narrow_columns(float* m, float k) {
    for (int column = 0; column < 4; ++column) m[column * 4] *= k;
}
inline void at_tilted_camera(::Ctx* c, uint64_t, void*) {
    if (const float k = narrower(); k != 1.0f) narrow_columns(at_address<float>(c->x[29] - 0x70), k);
}
inline void at_ui_cameras(::Ctx* c, uint64_t, void*) {
    update();
    const float k = narrower();
    if (k == 1.0f) return;
    for (size_t i = 0; i < g_places.matrix_count; ++i) narrow_columns(at_address<float>(c->x[19] + g_places.matrices[i]), k);
}

// The width in pixels of the first picture in a piece's file, 0 without one.
inline float picture_width(uint64_t piece) {
    if (!piece) return 0;
    const uint64_t file = read<uint64_t>(piece + g_places.picture_file);
    if (!file || std::memcmp(at_address<const char>(file), "LAHD", 4) != 0) return 0;
    const uint32_t part = read<uint32_t>(file + 0x2c);
    if (!part || part > 0x4000000) return 0;
    const uint32_t list = read<uint32_t>(file + part + 0x18);
    if (!list || list > 0x4000000) return 0;
    const float w = read<float>(file + part + list);
    return w > 0 && w < 16384 ? w : 0;
}

inline bool across_the_screen(const float* row) {
    const float left = std::min(row[3], row[3] + row[0]), right = std::max(row[3], row[3] + row[0]);
    return std::fabs(row[1]) < 1e-3f && left < -0.99f && right > 0.99f;
}
// Much wider than the screen is something to scroll in (a map), whose signs have to stay on it.
inline bool stays_wide(const float* row, float picture_w) { return across_the_screen(row) && std::fabs(row[0]) < 2.3f && picture_w < 512; }

inline void note(uint64_t place, float width, float picture_w, bool wide) {     // each kind once: what a report about a wrong piece needs
    static std::atomic<uint32_t> seen[64];
    const uint32_t key = static_cast<uint32_t>(place) * 31u + static_cast<uint32_t>(std::lround(width * 16)) * 7919u +
                         static_cast<uint32_t>(std::lround(picture_w)) * 104729u + 1u;
    for (auto& s : seen) {
        uint32_t none = 0;
        if (s.load(std::memory_order_relaxed) == key) return;
        if (s.compare_exchange_strong(none, key, std::memory_order_relaxed)) {
            NXLOG_I("wide", "a piece across the screen (%llx, %.2f screens wide, picture %.0f): %s", static_cast<unsigned long long>(place), width / 2,
                    picture_w, wide ? "stays wide" : "in its own shape");
            return;
        }
        if (none == key) return;
    }
}

inline void at_row(::Ctx* c, uint64_t addr, void* user) {
    const float k = narrower();
    if (k == 1.0f) return;
    const Row& r = *static_cast<const Row*>(user);
    float* row = at_address<float>(c->x[r.row]);
    if (across_the_screen(row)) {
        const float w = r.piece < 31 ? picture_width(c->x[r.piece]) : 0;
        const bool wide = stays_wide(row, w);
        note(addr & 0xffffffff, std::fabs(row[0]), w, wide);
        if (wide) return;
    }
    row[0] *= k;
    row[1] *= k;
    row[3] *= k;
}

inline thread_local bool t_whole_width = false;               // of the mask whose clip was stored last: its way back is worked out right after
inline void narrow_clip(float* xywh, float screen, float k) {
    t_whole_width = xywh[0] <= 0.5f && xywh[0] + xywh[2] >= screen - 0.5f;
    if (t_whole_width) return;
    const float middle = screen / 2;
    xywh[0] = std::ceil(middle + (xywh[0] - middle) * k);
    xywh[2] = std::ceil(xywh[2] * k);                         // whole pixels, as the game makes them
}
inline void at_clip(::Ctx* c, uint64_t, void*) {
    if (const float k = narrower(); k != 1.0f) narrow_clip(at_address<float>(c->x[g_places.clip_piece] + g_places.clip_at), g_places.screen_width(c), k);
}
inline void at_mask(::Ctx* c, uint64_t, void*) {
    const float k = narrower();
    if (k == 1.0f || t_whole_width) return;
    float* m = at_address<float>(c->x[0] + g_places.mask_at);
    m[0] /= k;
    m[4] /= k;
}

// The middle of the scene, in the shape the picture in a save has.
inline void at_save_picture(::Ctx* c, uint64_t, void*) {
    const float k = narrower();
    if (k == 1.0f) return;
    float* scale_offset = at_address<float>(c->x[2]);
    scale_offset[2] += scale_offset[0] * (1 - k) / 2;
    scale_offset[0] *= k;
}

// `section` and what `p` points to must outlive the game.
inline void install(uint64_t main_base, const char* section, const Places& p) {
    g_section = section;
    g_places = p;
    nxrt::hook_add_inline(main_base + p.camera, at_camera);
    nxrt::hook_add_inline(main_base + p.culling, at_culling);
    nxrt::hook_add_inline(main_base + p.ui_cameras, at_ui_cameras);
    if (p.tilted_camera) nxrt::hook_add_inline(main_base + p.tilted_camera, at_tilted_camera);
    for (size_t i = 0; i < p.row_count; ++i) nxrt::hook_add_inline(main_base + p.rows[i].at, at_row, const_cast<Row*>(&p.rows[i]));
    nxrt::hook_add_inline(main_base + p.clip, at_clip);
    nxrt::hook_add_inline(main_base + p.mask, at_mask);
    if (p.save_picture) nxrt::hook_add_inline(main_base + p.save_picture, at_save_picture);
}

inline constexpr nxrt::play::GameChoiceOption kShapes[] = {
    {"off", "16:9（原版）", "16:9 (original)"}, {"auto", "与窗口相同", "Same as the window"}, {"21:9", "21:9", "21:9"}, {"32:9", "32:9", "32:9"}};
constexpr nxrt::play::GameChoice row(const char* section) {
    return {.id = "monolith_picture_shape", .section = section, .key = "picture_shape", .label_zh = "画面比例", .label_en = "Picture shape",
            .desc_zh = "在超宽屏上向左右显示更多场景。菜单和界面保持原本的形状，位于画面中间的 16:9 区域；影片保持 16:9。横向细节来自同一幅画面，可用更高的输出分辨率弥补。实时生效。",
            .desc_en = "Shows more of the world to the left and right on an ultrawide screen. Menus and the HUD keep their shape, in a 16:9 area in the middle, "
                       "and films stay 16:9. The picture has the same detail across as before, spread wider: a higher output resolution makes up for that. "
                       "Applies live.",
            .options = kShapes, .option_count = 4};
}

}  // namespace nxrt::monolith::wide
