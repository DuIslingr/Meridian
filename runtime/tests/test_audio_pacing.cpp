// SPDX-License-Identifier: GPL-3.0-or-later
// The audio renderer's queue pacing policy (include/nxrt/audio_queue_pacing.h): when an underrun is seen, the safety queue target grows in bounded steps and falls slowly back;
// the wait between queue checks is computed from the queue level instead of polling every millisecond.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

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
