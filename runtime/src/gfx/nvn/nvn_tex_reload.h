// SPDX-License-Identifier: GPL-3.0-or-later
// A texture's storage as the GPU has it when it gets there (src/gfx/nvn/nvn_tex_reload.cpp): for storage a command of the GPU's writes that has not
// run yet, where the CPU would read the bytes from before.
#pragma once
#include <vector>

#include "nvn_texture_layout.h"
#include "nxrt/gfx.h"

namespace nxrt::nvn::be::gpu {

struct Frame;

// Records, outside a rendering pass, the conversion of all levels and layers of a block-linear texture at src + offset into rows in `*out`, and
// the regions that copy them into an image of the same format. The caller destroys *out once the submission has run. False: nothing recorded.
bool storage_to_rows(Frame& f, const TexLayout& L, VkBuffer src, VkDeviceSize offset, gfx::Buffer* out, std::vector<VkBufferImageCopy>* regions);
// The other way, for a box of one level and layer (x, w: bytes; y, h: rows of blocks), into the memory that holds that part of the storage.
struct StorageBox { uint32_t level, layer, x, y, z, w, h, d; };
struct StoragePart { uint64_t at, len; VkBuffer buffer; VkDeviceSize offset; };    // at: offset in the texture's storage
// The part of the storage the box can lie in. False: not a box this can write.
bool storage_box_range(const TexLayout& L, const StorageBox& b, uint64_t* lo, uint64_t* hi);
bool rows_to_storage(Frame& f, const TexLayout& L, const StorageBox& b, VkBuffer src, VkDeviceSize offset, uint64_t row_stride, uint64_t slice_stride,
                     const std::vector<StoragePart>& to);
void storage_to_rows_shutdown();

}  // namespace nxrt::nvn::be::gpu
