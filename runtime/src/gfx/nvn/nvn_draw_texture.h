// SPDX-License-Identifier: GPL-3.0-or-later
// nvnCommandBufferDrawTexture: a rectangle of a texture drawn into the first colour target without the game's shaders. Scissor, channel mask,
// blending, alpha test and the handle's sampler apply; depth, stencil and culling do not.
#pragma once
#include <cstdint>

#include "nxrt/gfx.h"

namespace nxrt::nvn::be::gpu {

struct Frame;

struct DrawTexture {
    VkImageView view = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    float dst[4] = {}, src[4] = {};      // x0, y0, x1, y1: in clip space of the viewport, and 0..1 in the texture
    int alpha_func = 7;                  // VkCompareOp
    float alpha_ref = 0;
    VkViewport viewport = {};
    VkRect2D scissor = {};
    float blend_color[4] = {};
    // the pass
    const VkFormat* color_formats = nullptr;
    uint32_t color_count = 0;
    VkFormat depth_format = VK_FORMAT_UNDEFINED;
    bool has_stencil = false;
    uint32_t samples = 1;
    VkPipelineColorBlendAttachmentState blend = {};      // of the first target; the others are not written
};
// Inside a pass open on f.cb. The caller binds its own pipeline and dynamic state again afterwards. False: nothing was drawn.
bool record_draw_texture(Frame& f, const DrawTexture& d);
void draw_texture_shutdown();

}  // namespace nxrt::nvn::be::gpu
