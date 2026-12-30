// SPDX-License-Identifier: GPL-3.0-or-later
// The swapchain's format for a normal (SDR) picture, out of those the surface offers. The picture is encoded already, so an sRGB format would encode it
// twice, and a colour space other than sRGB would show it as something it is not: both only when there is nothing else.
#pragma once
#include <vulkan/vulkan_core.h>

#include <vector>

namespace nxrt::gfx {

inline VkSurfaceFormatKHR pick_sdr_format(const std::vector<VkSurfaceFormatKHR>& offered) {
    const auto normal = [](const VkSurfaceFormatKHR& f) { return f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR; };
    for (const VkFormat want : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_A8B8G8R8_UNORM_PACK32, VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                                VK_FORMAT_A2R10G10B10_UNORM_PACK32, VK_FORMAT_R5G6B5_UNORM_PACK16, VK_FORMAT_B5G6R5_UNORM_PACK16})
        for (const VkSurfaceFormatKHR& f : offered)
            if (f.format == want && normal(f)) return f;
    for (const VkSurfaceFormatKHR& f : offered)
        if (normal(f)) return f;
    return offered.empty() ? VkSurfaceFormatKHR{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR} : offered[0];
}

}  // namespace nxrt::gfx
