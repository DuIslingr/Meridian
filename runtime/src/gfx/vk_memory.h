// SPDX-License-Identifier: GPL-3.0-or-later
// Choices about the GPU's memory, without a device so that the tests can make up the numbers.
#pragma once
#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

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

// The same for what programs may still have of the PC's memory (Windows: RAM and page file, to which AMD's driver charges video memory; Linux: the
// available RAM). A driver that gets none ends the program. Windows makes a page file larger once nine tenths are used, so less than a sixteenth
// is left only where it cannot. Nothing known: 0 of 0. (After Kalamar, MIT, and Inhale.)
inline bool ram_tight(uint64_t left, uint64_t total, bool was_tight) {
    const uint64_t low = std::min<uint64_t>(1536ull << 20, total / 16);
    return total && left < (was_tight ? low + low / 4 : low);
}

// What to give back once it is tight: until twice that much is free again.
inline uint64_t vram_short(uint64_t used, uint64_t budget) {
    const uint64_t want = 2 * std::clamp<uint64_t>(budget / 16, 128ull << 20, 512ull << 20), left = budget > used ? budget - used : 0;
    return budget && left < want ? want - left : 0;
}

// A part of a pool's copy, and which of them to give back for `need` bytes: the longest unused first, none used in the last `idle_s` seconds and
// none that may hold results of the GPU that are nowhere else. (After Puddz/Aionios-Native 017c23865, GPL-3.0.)
struct IdlePart {
    size_t pool = 0, part = 0;
    uint64_t bytes = 0;
    uint32_t idle_s = 0;
    bool only_copy = false;
};
inline std::vector<IdlePart> pick_idle(std::vector<IdlePart> all, uint64_t need, uint32_t idle_s) {
    std::erase_if(all, [idle_s](const IdlePart& p) { return p.only_copy || !p.bytes || p.idle_s < idle_s; });
    std::stable_sort(all.begin(), all.end(), [](const IdlePart& a, const IdlePart& b) { return a.idle_s > b.idle_s; });
    size_t n = 0;
    for (uint64_t got = 0; n < all.size() && got < need; ++n) got += all[n].bytes;
    all.resize(n);
    return all;
}

}  // namespace nxrt::gfx
