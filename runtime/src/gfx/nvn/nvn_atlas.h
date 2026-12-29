// SPDX-License-Identifier: GPL-3.0-or-later
// Whether a draw fills one piece of an atlas: a shadow cache, a sheet of decals or ground tiles that the game updates piece by piece. Such a
// target is drawn into all the time, but the piece itself does not come back in the next frame, so a draw into it must not be left out while
// its pipeline is built. (ProjectReLink 9fc9a8317d and timeLink c0ad309190 ask for 90 % cover of any target; here only for textures that look
// like an atlas, both sides a power of two, so that a scene drawn at a lower dynamic resolution never waits.)
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace nxrt::nvn::be::gpu {

inline bool atlas_piece(uint32_t tex_w, uint32_t tex_h, const float viewport[4]) {
    const auto pow2 = [](uint32_t v) { return v >= 256 && (v & (v - 1)) == 0; };
    if (!pow2(tex_w) || !pow2(tex_h)) return false;
    const float x0 = std::max(0.0f, std::min(viewport[0], viewport[0] + viewport[2])), x1 = std::min(static_cast<float>(tex_w), std::max(viewport[0], viewport[0] + viewport[2]));
    const float y0 = std::max(0.0f, std::min(viewport[1], viewport[1] + viewport[3])), y1 = std::min(static_cast<float>(tex_h), std::max(viewport[1], viewport[1] + viewport[3]));
    if (!(x1 > x0) || !(y1 > y0)) return false;         // nothing is drawn (or no viewport was set)
    return (x1 - x0) * (y1 - y0) < 0.9f * static_cast<float>(tex_w) * static_cast<float>(tex_h);
}

}  // namespace nxrt::nvn::be::gpu
