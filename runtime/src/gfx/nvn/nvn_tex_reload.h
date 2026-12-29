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
void storage_to_rows_shutdown();

}  // namespace nxrt::nvn::be::gpu
