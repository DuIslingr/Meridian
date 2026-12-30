// SPDX-License-Identifier: GPL-3.0-or-later
// Memory of our own in the place of a part of a pool that the driver does not take (src/gfx/nvn/nvn_pool_standin.cpp).
#pragma once
#include <cstdint>

#include "nxrt/gfx.h"

namespace nxrt::nvn::be::gpu {

struct StandIn;

// For the pool bytes [at, at + size), whole pages. Null: no memory for it either.
StandIn* standin_create(uint8_t* at, uint64_t size, VkBufferUsageFlags usage);
void standin_destroy(StandIn* s);              // the GPU is done with it
VkBuffer standin_buffer(const StandIn* s);
// Render thread: submission `serial`, which is being recorded (else: the last one, and a command of its own follows), reads or writes these bytes. What the CPU wrote goes in now, what the GPU writes comes
// back in standin_apply.
void standin_use(StandIn* s, uint64_t off, uint64_t size, uint64_t serial, bool recording);
// Any thread, before submissions up to `done` are reported as complete: their results into the pools.
void standin_apply(uint64_t done);
// A submission that has not been applied uses it.
bool standin_in_use(const StandIn* s);

}  // namespace nxrt::nvn::be::gpu
