// SPDX-License-Identifier: GPL-3.0-or-later
// One analog stick, from what the pad reports to what the game gets, for a program that reads the pads itself (play::live_pad_config() has
// the settings; play mode's own mapping is play/pad_map.cpp).
#pragma once
#include <algorithm>
#include <cmath>

namespace nxrt {

// x, y: -32767..32767, y up = +. (cx, cy) is the position the stick rests at (the page's calibration) and is taken off first. Travel up to
// `dead_zone` gives 0, and from there to `outer` (0.5..1, of full deflection) the output runs from 0 to full. outer 1 and centre 0: a plain
// dead zone.
inline void condition_stick(int* x, int* y, int cx, int cy, float dead_zone, float outer) {
    const float fx = static_cast<float>(std::clamp(*x - cx, -32767, 32767)) / 32767.0f;
    const float fy = static_cast<float>(std::clamp(*y - cy, -32767, 32767)) / 32767.0f;
    const float mag = std::sqrt(fx * fx + fy * fy);
    if (mag <= dead_zone || dead_zone >= 0.99f) { *x = *y = 0; return; }
    const float full = std::min(1.0f, std::max(std::clamp(outer, 0.5f, 1.0f), dead_zone + 0.05f));   // always past the dead zone
    const float scale = std::min(1.0f, (mag - dead_zone) / (full - dead_zone)) / mag;
    *x = std::clamp(static_cast<int>(std::lround(fx * scale * 32767.0f)), -32767, 32767);
    *y = std::clamp(static_cast<int>(std::lround(fy * scale * 32767.0f)), -32767, 32767);
}

// Adds a second source (-1..1) to a stick: keys the built-in layout holds and keys the player bound move it together, no further than its edge.
inline void add_to_stick(int* x, int* y, float ax, float ay) {
    if (ax == 0 && ay == 0) return;
    const float fx = static_cast<float>(*x) / 32767.0f + ax, fy = static_cast<float>(*y) / 32767.0f + ay;
    const float mag = std::max(1.0f, std::sqrt(fx * fx + fy * fy));
    *x = static_cast<int>(std::lround(fx / mag * 32767.0f));
    *y = static_cast<int>(std::lround(fy / mag * 32767.0f));
}

}  // namespace nxrt
