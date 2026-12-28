// SPDX-License-Identifier: GPL-3.0-or-later
// The console GPU's clock: 384 ticks in 625 ns (614.4 MHz). Counter reports and nvhost-ctrl-gpu's GET_GPU_TIME answer the same one, so a game may
// compare the two, or divide the ticks itself.
#pragma once
#include <chrono>
#include <cstdint>

namespace nxrt {

// Split so that nothing overflows.
constexpr uint64_t gpu_ticks_of_ns(uint64_t ns) { return ns / 625 * 384 + ns % 625 * 384 / 625; }
constexpr uint64_t ns_of_gpu_ticks(uint64_t t) { return t / 384 * 625 + t % 384 * 625 / 384; }

// Nanoseconds the GPU has been on: a second at the first call, so that no report holds 0.
inline uint64_t gpu_clock_ns() {
    static const auto t0 = std::chrono::steady_clock::now();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()) + 1000000000ull;
}

}  // namespace nxrt
