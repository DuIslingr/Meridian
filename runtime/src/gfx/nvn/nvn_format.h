// SPDX-License-Identifier: GPL-3.0-or-later
// NVNformat -> storage facts and Vulkan formats (S4d). The table is nvn_format.cpp.
#pragma once
#include <cstdint>

#include <volk.h>
#include <nvn/nvn.h>

namespace nxrt::nvn {

enum FormatAspect : uint8_t { kAspectColor = 0, kAspectDepth = 1, kAspectStencil = 2, kAspectDepthStencil = 3 };

struct FormatInfo {
    const char* name;            // NVN enum name without the NVN_FORMAT_ prefix, e.g. "RGBA8", "RGBA_ASTC_5x4"
    int nvn;                     // the NVNformat value
    uint8_t bytes;               // bytes of one texel (uncompressed) or of one block (compressed): the NVN storage unit
    uint8_t block_w, block_h;    // texels per block (1x1 for uncompressed)
    uint8_t aspect;              // FormatAspect
    uint8_t channels;            // 1..4
    bool srgb;                   // sRGB encoded colour
    bool compressed;             // block compressed (BCn, ASTC, ETC)
    bool astc;                   // ASTC LDR (astc_w x astc_h are block_w x block_h)
    bool bc;                     // BC1..BC7
    bool is_float, is_snorm, is_int, is_uint;   // numeric class of a colour format (all false: unorm)
    VkFormat vk;                 // the Vulkan format with the same texel layout and numeric class; VK_FORMAT_UNDEFINED if none
                                 // (for ASTC this is the ASTC Vulkan format; the BC7 stand-in is chosen by the image code)
    VkFormat vk_fallback;        // used when the GPU lacks `vk` (D24S8 -> D32_SFLOAT_S8_UINT, ...); UNDEFINED if none
};

// Null for NVN_FORMAT_NONE, out-of-range values and values the table does not know.
const FormatInfo* format_info(int nvn_format);
// `vk` has red and blue the other way round than the console's format: a view that shows them changes them back.
inline bool format_swaps_red_blue(const FormatInfo& f) { return f.nvn == NVN_FORMAT_RGB5 || f.nvn == NVN_FORMAT_RGB5A1 || f.nvn == NVN_FORMAT_RGB565; }
// Number of formats in the table (every NVN_FORMAT_* of nvn.h except NONE and LARGE).
int format_count();
const FormatInfo* format_at(int index);

// The format of a vertex attribute (nvnVertexAttribStateSetFormat): the Vulkan vertex-buffer format, VK_FORMAT_UNDEFINED
// for a value that is not a vertex format. Includes the integer, scaled (USCALED/SSCALED) and normalised forms NVN offers.
VkFormat vertex_format(int nvn_format);
// A Vulkan integer colour/vertex format (UINT or SINT of 8, 16 or 32 bits and the packed 2-10-10-10 forms), and whether it is the signed one.
bool vk_format_is_integer(VkFormat f);
void vk_integer_bits(VkFormat f, uint8_t bits[4]);      // of each component of an integer format, 0 for those it has not
bool vk_format_is_signed_int(VkFormat f);
// Bytes of one component of an uncompressed vertex format (a packed 32-bit format is one component of 4): what Vulkan wants an attribute's
// address to be a multiple of. *texel (if given): the bytes of the whole attribute.
uint32_t vertex_component_bytes(VkFormat f, uint32_t* texel = nullptr);

}  // namespace nxrt::nvn
