// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/mouse_menu.h"
#include "test_framework.h"

NXTEST_GROUP(mouse_menu)

using nxrt::input::ClickGate;
using nxrt::input::WheelSteps;

namespace {
// Presses seen by something that polls every 5 ms for this long.
int presses(WheelSteps& w, uint64_t* t, uint64_t ms, int dir) {
    int n = 0, last = 0;
    for (const uint64_t end = *t + ms; *t < end; *t += 5) {
        const int d = w.poll(*t);
        if (d == dir && last != dir) ++n;
        last = d;
    }
    return n;
}
}  // namespace

NXTEST(one_notch_is_one_press) {
    WheelSteps w;
    uint64_t t = 1000;
    w.add(1.0f);
    CHECK_EQ(presses(w, &t, 1000, 1), 1);
    w.add(-1.0f);
    CHECK_EQ(presses(w, &t, 1000, -1), 1);
}

NXTEST(notches_are_separate_presses) {
    WheelSteps w;
    uint64_t t = 1000;
    w.add(3.0f);
    CHECK_EQ(presses(w, &t, 2000, 1), 3);
}

NXTEST(parts_of_a_notch_add_up) {
    WheelSteps w;
    uint64_t t = 1000;
    for (int i = 0; i < 3; ++i) w.add(0.25f);
    CHECK_EQ(presses(w, &t, 300, 1), 0);
    w.add(0.25f);
    CHECK_EQ(presses(w, &t, 300, 1), 1);
}

NXTEST(a_spin_is_capped_and_turning_round_drops_the_rest) {
    WheelSteps w;
    uint64_t t = 1000;
    w.add(50.0f);
    CHECK_EQ(presses(w, &t, 5000, 1), WheelSteps::kMaxQueued);
    w.add(5.0f);
    w.add(-1.0f);
    CHECK_EQ(presses(w, &t, 2000, 1), 0);
}

NXTEST(the_click_that_focuses_the_window_is_not_a_press) {
    ClickGate g;
    CHECK_EQ(g.poll(false, 0, 0), 0u);
    CHECK_EQ(g.poll(true, 1, 10), 0u);    // focus and the button arrive together
    CHECK_EQ(g.poll(true, 1, 400), 0u);   // still held
    CHECK_EQ(g.poll(true, 0, 410), 0u);
    CHECK_EQ(g.poll(true, 1, 420), 1u);   // the next click counts
    CHECK_EQ(g.poll(false, 1, 430), 0u);  // a menu opened over it
    CHECK_EQ(g.poll(true, 0, 440), 0u);
    CHECK_EQ(g.poll(true, 1, 450), 0u);   // too soon after the focus came back
}
