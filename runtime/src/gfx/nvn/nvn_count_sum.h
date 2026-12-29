// SPDX-License-Identifier: GPL-3.0-or-later
// The running total of the samples-passed counter (src/gfx/nvn/nvn_count_sum.cpp). The console's counter goes on after a report; a Vulkan query
// has to end to be read. What the queries since the last reset have counted is added up here on the GPU.
#pragma once
#include <cstdint>
#include <vector>

#include "nxrt/gfx.h"

namespace nxrt::nvn::be::gpu {

struct Frame;

constexpr uint32_t kCountSumMax = 63;      // queries in one call

// Records, outside a rendering pass: total = (keep ? total : 0) + the results of these queries (64-bit occlusion queries, ended). The caller orders
// it against what comes after. False: nothing was recorded.
bool count_sum_add(Frame& f, VkQueryPool pool, const std::vector<uint32_t>& queries, bool keep);
VkBuffer count_sum_buffer();               // the total: 8 bytes at offset 0
// The total of another queue's counter comes in: the one in place is put away as `out`, then `in` is taken out (-1: nothing to keep, nothing to take).
constexpr int kCountSumQueues = 16;
void count_sum_swap(Frame& f, int out, int in);
void count_sum_shutdown();

}  // namespace nxrt::nvn::be::gpu
