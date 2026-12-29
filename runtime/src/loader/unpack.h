// SPDX-License-Identifier: GPL-3.0-or-later
// What program files are compressed with: LZ4 blocks (NSO), LZ4 frames (NRO), ZBIC (NSO of some Switch 2 programs).
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace nxrt::unpack {

// Each fills exactly dst_size bytes; false when the data is damaged or does not have that size.
bool lz4_block(const uint8_t* src, size_t n, uint8_t* dst, size_t dst_size);
bool lz4_frame(const uint8_t* src, size_t n, uint8_t* dst, size_t dst_size);
bool zbic(const uint8_t* src, size_t n, uint8_t* dst, size_t dst_size);

bool is_zbic(const uint8_t* src, size_t n);

}  // namespace nxrt::unpack
