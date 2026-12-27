// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/fast_start.h"

#include <thread>

#include "nxrt/kernel.h"
#include "test_framework.h"

NXTEST_GROUP(fast_start)

using nxrt::fast_start::Warp;

NXTEST(the_clock_is_untouched_until_asked) {
    Warp w;
    CHECK_EQ(w.apply(12345), 12345ull);
    w.set_speed(20000, 1, 100);
    CHECK_EQ(w.apply(20010), 20010ull);
}

NXTEST(speed_changes_carry_on_from_the_value_reached) {
    Warp w;
    w.set_speed(900, 4, 100);           // from 1000 on
    CHECK_EQ(w.apply(950), 950ull);
    CHECK_EQ(w.apply(1000), 1000ull);
    CHECK_EQ(w.apply(1010), 1040ull);
    w.set_speed(1050, 1, 50);           // from 1100 on
    CHECK_EQ(w.apply(1090), 1360ull);   // still at the old speed
    CHECK_EQ(w.apply(1100), 1400ull);
    CHECK_EQ(w.apply(1105), 1405ull);
}

NXTEST(a_change_before_the_last_one_took_effect) {
    Warp w;
    w.set_speed(900, 4, 100);           // from 1000 on
    w.set_speed(910, 1, 100);           // a button right after it: from 1100 on
    CHECK_EQ(w.apply(950), 950ull);
    CHECK_EQ(w.apply(1010), 1040ull);
    CHECK_EQ(w.apply(1100), 1400ull);
    CHECK_EQ(w.apply(1110), 1410ull);
}

NXTEST(the_game_clock_never_goes_back_across_changes) {
    Warp w;
    std::atomic<bool> stop{false}, back{false};
    std::thread reader([&] {
        uint64_t last = 0;
        while (!stop.load()) {
            const uint64_t t = w.apply(nxrt::kernel::raw_system_tick());
            if (t < last) back.store(true);
            last = t;
        }
    });
    for (int i = 0; i < 60; ++i) {
        w.set_speed(nxrt::kernel::raw_system_tick(), i % 2 ? 1 : 4, nxrt::kernel::tick_hz() / 20);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));   // closer together than the change is ahead
    }
    stop.store(true);
    reader.join();
    CHECK(!back.load());
}
