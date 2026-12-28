// SPDX-License-Identifier: GPL-3.0-or-later
// When to try again after the swapchain could not be created, and what to write to the log about it: a try waits for the GPU to be idle, and a
// surface that refuses one swapchain refuses the next frame's too.
#pragma once
#include <cstdint>

namespace nxrt::gfx {

class SwapchainRetry {
public:
    enum class Say { Nothing, Line, Explain };        // Explain, once: nothing was shown for ten seconds, name the GPU and the settings
    static constexpr int64_t kPauseMs = 500, kExplainMs = 10000;
    static constexpr uint32_t kLineEvery = 20;

    bool due(int64_t now_ms) const { return !fails_ || now_ms >= next_ms_; }
    Say failed(int64_t now_ms) {
        if (!fails_) first_ms_ = now_ms;
        next_ms_ = now_ms + kPauseMs;
        const uint32_t n = fails_++;
        if (!explained_ && now_ms - first_ms_ >= kExplainMs) {
            explained_ = true;
            return Say::Explain;
        }
        return n % kLineEvery == 0 ? Say::Line : Say::Nothing;
    }
    void succeeded() { *this = SwapchainRetry(); }

private:
    int64_t next_ms_ = 0, first_ms_ = 0;
    uint32_t fails_ = 0;
    bool explained_ = false;
};

}  // namespace nxrt::gfx
