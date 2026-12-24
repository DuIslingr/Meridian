// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/boot_progress.h"
#include "test_framework.h"

NXTEST_GROUP(boot_progress)

using nxrt::boot::Counts;
using nxrt::boot::view;

NXTEST(moves_only_with_finished_work) {
    Counts c;
    c.shaders_total = 100;
    c.frames_wanted = 150;
    CHECK(view(c).fraction == 0.0f);
    c.shaders_done = 50;
    const float half = view(c).fraction;
    CHECK(half > 0.0f);
    CHECK(view(c).label == "Loading shaders: 50 / 100");
    c.shaders_done = 100;
    c.modules_total = 7;
    c.modules_done = 3;
    CHECK(view(c).fraction > half);
    CHECK(view(c).label == "Loading the game code: 3 / 7");
    c.modules_done = 7;
    c.guest_running = true;
    c.guest_s = 1;
    const float started = view(c).fraction;
    c.guest_s = 90;   // a game that hangs before its first frame: the bar stands still, the label says where
    CHECK(view(c).fraction == started);
    CHECK(view(c).label == "Waiting for the game's first frame (90 s)");
}

NXTEST(ends_at_one_and_never_goes_past) {
    Counts c;
    c.shaders_done = c.shaders_total = 10;
    c.modules_done = c.modules_total = 7;
    c.guest_running = true;
    c.frames_wanted = 150;
    c.frames = 150;
    CHECK(view(c).fraction > 0.999f);
    c.frames = 9000;
    CHECK(view(c).fraction < 1.001f);
}

NXTEST(no_shader_read_ahead_counts_as_done) {
    Counts c;
    c.modules_done = c.modules_total = 7;
    c.guest_running = true;
    c.frames = c.frames_wanted = 1;
    CHECK(view(c).fraction > 0.999f);
}
