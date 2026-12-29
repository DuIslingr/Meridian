// SPDX-License-Identifier: GPL-3.0-or-later
// The audio renderer's queue pacing policy (include/nxrt/audio_queue_pacing.h): when an underrun is seen, the safety queue target grows in bounded steps and falls slowly back;
// the wait between queue checks is computed from the queue level instead of polling every millisecond.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "../src/services/audren/Dsp/OutputLimiter.h"
#include "nxrt/audio_queue_pacing.h"
#include "test_framework.h"

NXTEST_GROUP(audio_pacing)

using namespace nxrt;

namespace {
constexpr int64_t kMs = 1'000'000;
}

NXTEST(queue_pacing_raises_after_an_underrun_and_decays_when_clean) {
    audio::AudioQueuePacing pacing;
    pacing.reset(0, 0);
    CHECK_EQ(pacing.target_ns(), 40 * kMs);

    // One new underrun raises the target one step; asking again with the same total does nothing.
    CHECK_EQ(pacing.observe(1, 1'000 * kMs), 60 * kMs);
    CHECK_EQ(pacing.observe(1, 2'000 * kMs), 0);
    CHECK_EQ(pacing.target_ns(), 60 * kMs);
    CHECK_EQ(pacing.observe(2, 3'000 * kMs), 80 * kMs);
    CHECK_EQ(pacing.observe(3, 4'000 * kMs), 0);
    CHECK_EQ(pacing.target_ns(), 80 * kMs);   // never above the 80 ms ceiling

    // The clean window restarts at the last underrun: 29 s later nothing has changed, just after 30 s it steps down 5 ms.
    CHECK_EQ(pacing.observe(3, 33'000 * kMs), 0);
    CHECK_EQ(pacing.observe(3, 34'001 * kMs), 75 * kMs);
    CHECK_EQ(pacing.target_ns(), 75 * kMs);
    // Slowly back to the 40 ms baseline, never below it.
    int64_t now = 34'001 * kMs;
    for (int i = 0; i < 20; ++i) {
        now += 30'001 * kMs;
        pacing.observe(3, now);
    }
    CHECK_EQ(pacing.target_ns(), 40 * kMs);

    // A sink that is replaced starts its counters at zero: the target is kept and the clean window restarts.
    pacing.observe(4, now + 1 * kMs);
    const int64_t raised = pacing.target_ns();
    CHECK_EQ(raised, 60 * kMs);
    const int64_t at_reset = now + 2 * kMs;
    CHECK_EQ(pacing.observe(0, at_reset), 0);
    CHECK_EQ(pacing.target_ns(), raised);
}

NXTEST(decay_window_can_be_shortened_for_tests) {
    audio::AudioQueuePacing pacing;
    pacing.set_decay_after_ns_for_tests(100 * kMs);
    pacing.reset(0, 0);
    CHECK_EQ(pacing.observe(1, 50 * kMs), 60 * kMs);
    CHECK_EQ(pacing.observe(1, 149 * kMs), 0);
    CHECK_EQ(pacing.observe(1, 150 * kMs), 55 * kMs);   // 100 ms after the underrun was observed at 50 ms
    CHECK_EQ(pacing.observe(1, 249 * kMs), 0);
    CHECK_EQ(pacing.observe(1, 250 * kMs), 50 * kMs);
}

NXTEST(queue_pacing_sleeps_until_the_queue_reaches_the_target) {
    constexpr int64_t kTarget = 40 * kMs;
    constexpr int64_t kGiveUp = 100 * kMs;
    CHECK_EQ(audio::AudioQueuePacing::wait_ns(45 * kMs, kTarget, kGiveUp, 0), 5 * kMs);
    CHECK_EQ(audio::AudioQueuePacing::wait_ns(40 * kMs, kTarget, kGiveUp, 0), 0);
    CHECK_EQ(audio::AudioQueuePacing::wait_ns(39 * kMs, kTarget, kGiveUp, 0), 0);
    // The wait is capped by the give-up time so a stuck device cannot stall the guest.
    CHECK_EQ(audio::AudioQueuePacing::wait_ns(500 * kMs, kTarget, kGiveUp, 0), 100 * kMs);
    CHECK_EQ(audio::AudioQueuePacing::wait_ns(45 * kMs, kTarget, kGiveUp, kGiveUp), 0);
    // A tiny remainder still sleeps at least 1 ms instead of spinning.
    CHECK_EQ(audio::AudioQueuePacing::wait_ns(40 * kMs + 1000, kTarget, kGiveUp, 0), audio::AudioQueuePacing::kMinWaitNs);
}

namespace {
struct Simulated { int64_t longest_gap = 0, low = 1 << 30, high = 0; int close = 0, dry = 0, frames = 0; };
// Two minutes of a device that takes `period` ns at a time and runs `ppm` faster than the host's clock. The first ten seconds do not count.
// `stall_at`: the renderer sleeps 35 ms then.
Simulated simulate(int64_t period, double ppm, int64_t stall_at = -1) {
    audio::AudioFrameClock clock;
    constexpr int64_t kTarget = 40 * kMs, kEnd = 120'000 * kMs, kCount = 10'000 * kMs;
    Simulated r;
    int64_t now = 0, queued = 0, last = 0;
    double device = 0;
    const double real_period = static_cast<double>(period) / (1 + ppm / 1e6);
    const auto advance = [&](int64_t to) {
        while (device + real_period <= static_cast<double>(to)) {
            device += real_period;
            if (queued < period && device > static_cast<double>(kCount)) ++r.dry;
            queued = std::max<int64_t>(0, queued - period);
        }
        now = std::max(now, to);
    };
    while (now < kEnd) {
        queued += 5 * kMs;
        if (now > kCount) {
            const int64_t gap = now - last;
            r.longest_gap = std::max(r.longest_gap, gap);
            r.close += gap < 2 * kMs;
            r.low = std::min(r.low, queued);
            r.high = std::max(r.high, queued);
            ++r.frames;
        }
        last = now;
        if (stall_at >= 0 && now >= stall_at) {
            stall_at = -1;
            advance(now + 35 * kMs);
        }
        if (queued > kTarget + audio::AudioFrameClock::kPeriodNs) {
            while (queued > kTarget + audio::AudioFrameClock::kPeriodNs) advance(now + kMs);
            clock.restart(now);
        } else {
            advance(now + clock.wait_ns(queued, kTarget, now) + 60'000);       // a sleep ends a little late
        }
    }
    return r;
}
}  // namespace

NXTEST(renderer_frames_come_evenly_whatever_the_device_period) {
    for (const int64_t period : {5'333'333ll, 10'666'667ll, 21'333'333ll}) {
        for (const double ppm : {-300.0, 0.0, 300.0}) {
            const Simulated r = simulate(period, ppm);
            const std::string what = std::to_string(period) + " ns, " + std::to_string(ppm) + " ppm";
            CHECK_MSG(r.longest_gap < 7 * kMs, what + ": gap " + std::to_string(r.longest_gap));
            CHECK_MSG(r.close == 0, what);                                    // no two frames at once
            CHECK_MSG(r.dry == 0, what);
            CHECK_MSG(r.high <= 70 * kMs && r.low >= 10 * kMs, what + ": level " + std::to_string(r.low) + " to " + std::to_string(r.high));
        }
    }
}

NXTEST(renderer_catches_up_after_a_stall_without_running_dry) {
    const Simulated r = simulate(10'666'667, 0, 60'000 * kMs);
    CHECK_EQ(r.dry, 0);
    CHECK(r.close <= 3);
    CHECK(r.low >= 0);
}

NXTEST(limiter_leaves_normal_sound_alone_and_keeps_loud_sound_below_full_scale) {
    audren::OutputLimiter l;
    for (int i = 0; i < 100; ++i) l.Frame(30000.0f);
    CHECK(!l.Active());
    l.Frame(65534.0f);                                                        // twice full scale
    CHECK(l.Active());
    CHECK(65534.0f * l.Gain(239, 240) <= 32767.0f);
    CHECK(65534.0f * l.Gain(32, 240) <= 32767.0f);
    CHECK(l.Gain(0, 240) > 0.9f);                                             // no step at the start
    float before = l.Gain(239, 240);
    for (int i = 0; i < 40; ++i) {
        l.Frame(1000.0f);
        CHECK(l.Gain(239, 240) >= before);
        before = l.Gain(239, 240);
    }
    CHECK(!l.Active());
    l.Frame(std::nanf(""));
    CHECK(!l.Active());
}
