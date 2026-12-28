// SPDX-License-Identifier: GPL-3.0-or-later
// Settings the page keeps in controls.ini but that the main ini overrides: [gfx] present_mode over [display] vsync, [gfx] window_width and
// window_height over [display] width and height, [upscale] mode and sharpness over the same keys of controls.ini. With such a key set, a
// change on the page had no effect (VSync) or was gone after a restart (the others). So the page shows what is in force, and a change the
// player makes also goes into the overriding key. A key that is not set stays unset: controls.ini decides then, as before.
#pragma once
#include <cmath>
#include <string>
#include <vector>

#include "nxrt/config.h"
#include "play_types.h"

namespace nxrt::play {

struct IniChange {
    const char* section;
    const char* key;
    std::string value;
};

inline bool ini_sets(const char* section, const char* key) { return config_has(section, key) && !config_get_str(section, key, "").empty(); }

// The word [upscale] mode takes for a mode the page offers (off, FSR 1, NIS), nullptr for the others.
inline const char* spatial_mode_word(extras::UpscaleMode m) {
    switch (m) {
        case extras::UpscaleMode::Off: return "off";
        case extras::UpscaleMode::Fsr1: return "fsr1";
        case extras::UpscaleMode::Nis: return "nis";
        default: return nullptr;
    }
}

// What the overriding keys must become after the player changed `was` to `now`.
inline std::vector<IniChange> ini_changes(const Settings& was, const Settings& now) {
    std::vector<IniChange> out;
    // Off is immediate, as without the key: mailbox becomes vsync on a screen that does not offer it. The page cannot name the other modes.
    if (now.display.vsync != was.display.vsync && ini_sets("gfx", "present_mode"))
        out.push_back({"gfx", "present_mode", now.display.vsync ? "fifo" : "immediate"});
    if ((now.display.width != was.display.width || now.display.height != was.display.height) && config_get_int("gfx", "window_width", 0) > 0) {
        out.push_back({"gfx", "window_width", std::to_string(now.display.width)});      // 0 x 0 (Auto) removes the override
        out.push_back({"gfx", "window_height", std::to_string(now.display.height)});
    }
    const auto& u0 = was.extras.upscale;
    const auto& u1 = now.extras.upscale;
    if (u1.mode != u0.mode && ini_sets("upscale", "mode"))
        if (const char* word = spatial_mode_word(u1.mode)) out.push_back({"upscale", "mode", word});
    if (std::fabs(u1.sharpness - u0.sharpness) > 1e-4 && ini_sets("upscale", "sharpness")) {
        std::string v = std::to_string(u1.sharpness);
        out.push_back({"upscale", "sharpness", v.substr(0, v.find('.') + 3)});
    }
    return out;
}

// At start-up: the page's settings take the values the ini puts in force. ([upscale] is merged with the other display extras.)
inline void show_ini_values(DisplaySettings* d) {
    const std::string pm = config_get_str("gfx", "present_mode", "");
    if (pm == "fifo" || pm == "fifo_relaxed") d->vsync = true;
    else if (pm == "mailbox" || pm == "immediate") d->vsync = false;
    const int w = static_cast<int>(config_get_int("gfx", "window_width", 0)), h = static_cast<int>(config_get_int("gfx", "window_height", 0));
    if (w > 0 && h > 0) {
        d->width = w;
        d->height = h;
    }
}

}  // namespace nxrt::play
