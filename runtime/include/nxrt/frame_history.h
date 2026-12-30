// SPDX-License-Identifier: GPL-3.0-or-later
// The last frames given to the display, for the Switch 2 calls nn::vi::ListFrameHistory and GetLatestFrameNumber. The SDK keeps them where the
// console's NVN driver presents; here nvnQueuePresentTexture notes them. Unreal's Switch code learns only from them that a frame was shown and
// waits for ever without (after Lichii, GPL-3.0-or-later).
#pragma once
#include <algorithm>
#include <cstdint>
#include <mutex>

namespace nxrt {

struct FrameInfo {                       // nn::vi::FrameInfo
    uint32_t status = 0, pad = 0;        // 1 queued, 2 shown
    uint64_t number = 0;                 // from 1
    int64_t queued = 0, shown = 0, shown_again = 0;      // console ticks
};
static_assert(sizeof(FrameInfo) == 40);

class FrameHistory {
public:
    static constexpr int kKept = 8;
    // Its number, for shown(): two threads may present at once.
    uint64_t queued(int64_t tick) {
        std::lock_guard<std::mutex> lk(mu_);
        ++latest_;
        ring_[latest_ % kKept] = {1, 0, latest_, tick, 0, 0};
        return latest_;
    }
    // That one is on its way to the screen; the present that follows it does not wait for the glass, so neither does the game.
    void shown(uint64_t number, int64_t tick) {
        std::lock_guard<std::mutex> lk(mu_);
        FrameInfo& f = ring_[number % kKept];
        if (number && f.number == number) f.status = 2, f.shown = f.shown_again = tick;
    }
    // Newest first; without a place to write to, how many there can be.
    int list(FrameInfo* out, int count) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!out) return kKept;
        const int n = static_cast<int>(std::min<uint64_t>(latest_, static_cast<uint64_t>(std::clamp(count, 0, kKept))));
        for (int i = 0; i < n; ++i) out[i] = ring_[(latest_ - static_cast<uint64_t>(i)) % kKept];
        return n;
    }
    uint64_t latest() {
        std::lock_guard<std::mutex> lk(mu_);
        return latest_;
    }

private:
    std::mutex mu_;
    FrameInfo ring_[kKept];
    uint64_t latest_ = 0;
};

inline FrameHistory& frame_history() {
    static FrameHistory h;
    return h;
}

}  // namespace nxrt
