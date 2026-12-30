// SPDX-License-Identifier: GPL-3.0-or-later
// Keys as a stick (src/gfx/host/live_input.h).
#include "../src/gfx/host/live_input.h"
#include "nxrt/stick.h"
#include "test_framework.h"

NXTEST_GROUP(live_input)

using nxrt::host::key_axis;

NXTEST(a_diagonal_is_as_long_as_a_straight_push) {
    CHECK_EQ(key_axis(true, false, false), 32767);
    CHECK_EQ(key_axis(false, true, false), -32767);
    CHECK_EQ(key_axis(true, true, true), 0);            // opposite keys cancel
    const double d = key_axis(true, false, true);
    CHECK(2 * d * d <= 32767.0 * 32767.0);
    CHECK(2 * d * d > 32700.0 * 32700.0);
    CHECK_EQ(key_axis(false, true, true), -static_cast<int>(d));
}

NXTEST(two_sources_move_a_stick_together) {
    int x = 0, y = 32767;
    nxrt::add_to_stick(&x, &y, 0, 0);
    CHECK(x == 0 && y == 32767);
    nxrt::add_to_stick(&x, &y, 1, 0);               // forward held, the bound key goes right: both, no longer than a full push
    CHECK_EQ(x, y);
    CHECK(x > 23000 && x < 23200);
    x = y = 0;
    nxrt::add_to_stick(&x, &y, -0.5f, 0);
    CHECK(x < -16300 && x > -16450 && y == 0);
}
