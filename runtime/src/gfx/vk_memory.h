// SPDX-License-Identifier: GPL-3.0-or-later
// Choices about the GPU's memory, without a device so that the tests can make up the numbers.
#pragma once
#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <cstdint>

namespace nxrt::gfx {

constexpr VkDeviceSize kSmallBarHeap = 1024ull << 20;      // a mapped part of the video memory below this is the fixed window of a card without resizable BAR
constexpr VkDeviceSize kSmallBarSpare = 32ull << 20;

// The memory types a mapped buffer of `size` bytes may use, as a mask (0: all). used/budget: per heap, as VK_EXT_memory_budget gives them.
// upload_system: no device-local ones. Else only a nearly full small BAR heap is left out: the driver refuses every buffer there, while its
// budget still shows a few MiB, so each new buffer would cost a failed vkAllocateMemory first.
inline uint32_t mapped_buffer_types(const VkPhysicalDeviceMemoryProperties& mp, const uint64_t* used, const uint64_t* budget, VkDeviceSize size, bool upload_system) {
    uint32_t bits = 0;
    bool left_out = false;
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        const VkMemoryPropertyFlags f = mp.memoryTypes[i].propertyFlags;
        if (!(f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) continue;
        const uint32_t h = mp.memoryTypes[i].heapIndex;
        bool skip = false;
        if (f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
            const uint64_t left = budget[h] > used[h] ? budget[h] - used[h] : 0;
            skip = upload_system || (mp.memoryHeaps[h].size < kSmallBarHeap && left < size + kSmallBarSpare);
        }
        if (skip) { left_out = true; continue; }
        bits |= 1u << i;
    }
    return left_out ? bits : 0;
}

// Whether the video memory is nearly used up: under a sixteenth of the budget left (at least 128 MiB, at most 512), and until twice that is free again.
inline bool vram_tight(uint64_t used, uint64_t budget, bool was_tight) {
    if (!budget) return false;
    const uint64_t left = budget > used ? budget - used : 0;
    const uint64_t low = std::clamp<uint64_t>(budget / 16, 128ull << 20, 512ull << 20);
    return left < (was_tight ? low * 2 : low);
}

}  // namespace nxrt::gfx
