// SPDX-License-Identifier: GPL-3.0-or-later
// Not in Ryujinx: a loud mix (5.1 folded to stereo in a battle) goes over full scale, and cutting the tops off crackles. The gain goes down for
// a frame that would, and comes back over about 150 ms; a mix that stays below 95 % is not touched at all. After AgeOfCalamityRecomp 54d8b21a.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace nxrt::audren {

class OutputLimiter {
  public:
    static constexpr float kCeiling = 0.95f * 32767.0f;
    static constexpr float kRelease = 1.0f / 30.0f;      // per frame of 5 ms
    static constexpr int32_t kAttack = 32;               // samples over which the gain moves down: no step to hear

    // The loudest sample of the next frame (full scale: 32767). Sets the gain it is played with.
    void Frame(float peak) {
        from_ = to_;
        to_ = std::min(1.0f, to_ + kRelease);
        if (std::isfinite(peak) && peak * to_ > kCeiling) to_ = kCeiling / peak;
    }
    bool Active() const { return from_ < 1.0f || to_ < 1.0f; }
    // Gain of sample `i` of `count`: down quickly, up over the whole frame.
    float Gain(int32_t i, int32_t count) const {
        const int32_t over = to_ < from_ ? std::min(kAttack, count) : count;
        return i >= over ? to_ : from_ + (to_ - from_) * static_cast<float>(i + 1) / static_cast<float>(over);
    }

  private:
    float from_ = 1.0f, to_ = 1.0f;
};

}  // namespace nxrt::audren
