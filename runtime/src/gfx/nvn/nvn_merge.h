// SPDX-License-Identifier: GPL-3.0-or-later
// Memory that the GPU and the game write side by side, put together word by word on the GPU (src/gfx/nvn/nvn_merge.cpp).
#pragma once
#include <cstdint>

#include "nxrt/gfx.h"

namespace nxrt::nvn::be::gpu {

struct Frame;

struct MergeRange {
    VkBuffer buffer;            // with STORAGE_BUFFER usage
    VkDeviceSize size;          // of the whole buffer (0: not known, bound by the range alone)
    VkDeviceSize offset;        // a multiple of 4
};
enum class Merge : uint32_t {
    Changed = 0,                // to = from where from differs from before
    Untouched = 1,              // to = from where to still is before
    UntouchedBoth = 2,          // the same, and before = from there
};
// Records it for `bytes` (a multiple of 4) into cb, outside a rendering pass; binds a compute pipeline. The caller orders it against what comes
// before and after. False: nothing was recorded.
bool merge_words(Frame& f, VkCommandBuffer cb, Merge mode, const MergeRange& from, const MergeRange& before, const MergeRange& to, uint64_t bytes);
void merge_shutdown();

}  // namespace nxrt::nvn::be::gpu
