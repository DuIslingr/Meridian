// SPDX-License-Identifier: GPL-3.0-or-later
// Keys as a stick (src/gfx/host/live_input.h).
#include "../src/gfx/host/live_input.h"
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
