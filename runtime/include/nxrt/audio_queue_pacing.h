// SPDX-License-Identifier: GPL-3.0-or-later
// Queue pacing policy for the audio renderer (AudioProcessor::Wait) and for games that mix themselves (src/x2_audio301.cpp). From EmblemWeave
// by XiON DiGiTaL (671d84c2, 2bb114ef; GPL-3.0-or-later). The renderer keeps a small safety margin of audio queued on a
// device with its own clock. A CPU stall (shader compilation, asset loading, a busy cutscene) can empty that margin and cause an
// audible underrun. The policy then raises the target by one bounded step (40 -> 60 -> 80 ms) so a repeated spike does not click
// again, and lowers it slowly back to the 40 ms baseline after 30 s without another underrun. Latency therefore only grows when
// the machine has actually starved the device, and never exceeds 80 ms.
#pragma once
#include <algorithm>
#include <cstdint>

namespace nxrt::audio {

class AudioQueuePacing {
  public:
    static constexpr int64_t kBaseTargetNs = 40'000'000;
    static constexpr int64_t kMaxTargetNs = 80'000'000;
    static constexpr int64_t kRaiseStepNs = 20'000'000;
    static constexpr int64_t kDecayStepNs = 5'000'000;
    static constexpr int64_t kDecayAfterNs = 30'000'000'000;
    static constexpr int64_t kMinWaitNs = 1'000'000;

    // Start at the baseline target and take the sink's current underrun count as the reference.
    void reset(int64_t now_ns, uint64_t underruns) {
        target_ns_ = kBaseTargetNs;
        last_underruns_ = underruns;
        healthy_since_ns_ = now_ns;
    }

    int64_t target_ns() const { return target_ns_; }
    uint64_t last_underruns() const { return last_underruns_; }

    // Test seam: shorten the clean window so an integration test can observe the decay path without waiting 30 s. Reset keeps
    // the configured window; production leaves the 30 s default in place.
    void set_decay_after_ns_for_tests(int64_t decay_after_ns) { decay_after_ns_ = std::max<int64_t>(0, decay_after_ns); }

    // Feed the sink's total underrun count. Returns the new target in ns when it changed, otherwise 0.
    int64_t observe(uint64_t underruns, int64_t now_ns) {
        if (underruns > last_underruns_) {
            last_underruns_ = underruns;
            healthy_since_ns_ = now_ns;
            if (target_ns_ < kMaxTargetNs) {
                target_ns_ = std::min(kMaxTargetNs, target_ns_ + kRaiseStepNs);
                return target_ns_;
            }
            return 0;
        }
        if (underruns < last_underruns_) {
            // A new sink or a reopened stream starts its counters at zero. Keep the current target and restart the clean window.
            last_underruns_ = underruns;
            healthy_since_ns_ = now_ns;
            return 0;
        }
        if (target_ns_ > kBaseTargetNs && now_ns >= healthy_since_ns_ + decay_after_ns_) {
            target_ns_ = std::max(kBaseTargetNs, target_ns_ - kDecayStepNs);
            healthy_since_ns_ = now_ns;
            return target_ns_;
        }
        return 0;
    }

    // How long the pacing thread may sleep before it checks the queue again. Sleeps until the queue would drain to target_ns,
    // capped by the caller's give-up time. A positive wait is at least 1 ms so a tiny remainder does not turn into a spin.
    static int64_t wait_ns(int64_t queued_ns, int64_t target_ns, int64_t give_up_ns, int64_t now_ns) {
        if (queued_ns <= target_ns || now_ns >= give_up_ns) return 0;
        const int64_t drain = queued_ns - target_ns;
        const int64_t budget = give_up_ns - now_ns;
        return std::max(drain < budget ? drain : budget, kMinWaitNs);
    }

  private:
    int64_t target_ns_ = kBaseTargetNs;
    int64_t healthy_since_ns_ = 0;
    int64_t decay_after_ns_ = kDecayAfterNs;
    uint64_t last_underruns_ = 0;
};

// When the renderer makes its next 5 ms frame. The queue of a sound card falls in steps of a device period (21 ms is usual), so rendering
// whenever there is room makes four frames in a row and then none for 21 ms. The game updates its audio once per frame: in a burst all but the
// first are rendered from one and the same state (a voice whose next buffer the game was about to queue runs dry), and a thread that waits for
// the next update waits up to 21 ms. So the frames keep a clock of their own, and the queue level only steers it. After ReTri d5ddfb6ed1 and the
// update gate of AnkaNative (both MIT).
class AudioFrameClock {
  public:
    static constexpr int64_t kFrameNs = 5'000'000;
    static constexpr int64_t kPeriodNs = 22'000'000;     // the step a queue level falls in, about
    static constexpr int64_t kEmptyNs = 10'000'000;      // less than this queued: no time to lose

    void reset() { *this = AudioFrameClock(); }

    // A frame has just been queued. How long to wait before the next one is made; `target_ns`: the level to keep (AudioQueuePacing).
    int64_t wait_ns(int64_t queued_ns, int64_t target_ns, int64_t now_ns) {
        const double level = static_cast<double>(queued_ns);
        average_ = average_ < 0 ? static_cast<double>(target_ns) : average_ + (level - average_) / 64;
        if (queued_ns < target_ns - kPeriodNs) filling_ = true;
        else if (queued_ns >= target_ns - kFrameNs) filling_ = false;
        // At most 1 % faster or slower: enough for any two clocks, and nobody is woken noticeably early or late.
        const double off = std::clamp((average_ - static_cast<double>(target_ns)) / static_cast<double>(target_ns), -1.0, 1.0);
        int64_t step = kFrameNs + static_cast<int64_t>(off * static_cast<double>(kFrameNs / 100));
        if (filling_) step = queued_ns < kEmptyNs ? 0 : kFrameNs / 2;      // catch up, but leave the game time to answer each frame
        next_ = next_ && now_ns - next_ < 2 * kFrameNs ? next_ + step : now_ns + step;
        return std::max<int64_t>(0, next_ - now_ns);
    }
    // The queue was so full that the renderer had to wait for the device: go on from now.
    void restart(int64_t now_ns) { next_ = now_ns; }

  private:
    int64_t next_ = 0;
    double average_ = -1;
    bool filling_ = true;                                // at the start the queue is empty
};

}  // namespace nxrt::audio
