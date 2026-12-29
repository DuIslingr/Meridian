// SPDX-License-Identifier: GPL-3.0-or-later
// Copies between a buffer and a depth-stencil image in the console's texel layout (src/gfx/nvn/nvn_depth_copy.cpp). Vulkan copies depth and
// stencil as two separate planes in the image's own format; the console has one packed texel (DEPTH24_STENCIL8, DEPTH32F_STENCIL8), and DEPTH24
// is a float image on GPUs without a 24-bit one. The planes go through a scratch buffer and a small compute shader.
#pragma once
#include <cstdint>

#include "nxrt/gfx.h"

namespace nxrt::nvn::be::gpu {

struct Frame;

// Whether a copy of an image of `vk`, which stands for the NVN format `nvn`, needs the conversion. False: the bytes agree, one plain copy does it.
bool depth_copy_converts(int nvn, VkFormat vk);

struct DepthCopy {
    int nvn_format = 0;
    VkFormat vk_format = VK_FORMAT_UNDEFINED;
    VkImage image = VK_NULL_HANDLE;      // in TRANSFER_DST_OPTIMAL (to_image) or TRANSFER_SRC_OPTIMAL
    VkBufferImageCopy region = {};       // imageSubresource (level and layers), imageOffset and imageExtent; the buffer fields are not read
    VkBuffer buffer = VK_NULL_HANDLE;
    uint64_t offset = 0, row_stride = 0, image_stride = 0;     // bytes, console layout
    bool to_image = false;
};
// Records the copy outside a rendering pass; the caller orders it against what comes before and after. False: nothing was recorded (no memory).
bool record_depth_copy(Frame& f, const DepthCopy& c);

// A nearest-texel scaling of a rectangle from one depth-stencil image to another of the same format, for GPUs that cannot blit into the format
// (RADV: "Don't support blitting surfaces with depth/stencil"). Layouts and regions as for vkCmdBlitImage; `aspects`: what is written.
struct DepthScale {
    VkImage src = VK_NULL_HANDLE, dst = VK_NULL_HANDLE;
    VkImageLayout src_layout = VK_IMAGE_LAYOUT_UNDEFINED, dst_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageAspectFlags aspects = 0;
};
bool record_depth_scale(Frame& f, const DepthScale& c, const VkImageBlit& region);
void depth_copy_shutdown();

}  // namespace nxrt::nvn::be::gpu
