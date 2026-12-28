// SPDX-License-Identifier: GPL-3.0-or-later
// The engine's picture settings (nxrt/monolith/picture.h): what each kind of place does to the registers, and that a change applies at once.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

#include "nxrt/monolith/frame.h"
#include "nxrt/monolith/picture.h"
#include "test_framework.h"

NXTEST_GROUP(addon_monolith_picture)

namespace {
namespace pic = nxrt::monolith::picture;
using pic::Kind;

std::unique_ptr<::Ctx> run(Kind k, float s0 = 0, float s1 = 0, float s2 = 0) {
    auto c = std::make_unique<::Ctx>();
    c->x[8] = c->x[9] = 1;
    c->v[0].f[0] = s0, c->v[1].f[0] = s1, c->v[2].f[0] = s2;
    pic::hook_of(k)(c.get(), 0, nullptr);
    return c;
}
}  // namespace

NXTEST(distances_follow_the_setting) {
    pic::g_section = "pictest";
    CHECK(run(Kind::Squared1, 0, 400)->v[1].f[0] == 100.0f);      // the default: twice as far
    nxrt::config_set("pictest", "detail_distance", "4");
    CHECK(run(Kind::Squared0, 1600)->v[0].f[0] == 100.0f);
    auto c = run(Kind::Sum10, 160, 320);
    CHECK(c->v[0].f[0] + c->v[1].f[0] == 30.0f);
    c = run(Kind::Sum21, 7, 160, 320);
    CHECK(c->v[0].f[0] == 7.0f && c->v[1].f[0] + c->v[2].f[0] == 30.0f);
    CHECK(run(Kind::Area0, 0.25f)->v[0].f[0] == 4.0f);
    CHECK(run(Kind::Area0, 2.0f)->v[0].f[0] == 16.0f);
    CHECK(run(Kind::Area0, 40.0f)->v[0].f[0] == 40.0f);           // never less than the game's own
    nxrt::config_set("pictest", "detail_distance", "nan");
    CHECK(run(Kind::Squared1, 0, 400)->v[1].f[0] == 400.0f);
    nxrt::config_set("pictest", "detail_distance", "4");
    nxrt::config_set("pictest", "view_distance", "false");
    CHECK(run(Kind::Squared1, 0, 400)->v[1].f[0] == 400.0f);
}

NXTEST(effects_are_on_until_switched_off) {
    pic::g_section = "pictest";
    CHECK(run(Kind::BlurX8)->x[8] == 1 && run(Kind::FieldX9)->x[9] == 1 && run(Kind::OutlineS0, 3)->v[0].f[0] == 3.0f);
    nxrt::config_set("pictest", "motion_blur", "false");
    CHECK(run(Kind::BlurX8)->x[8] == 0 && run(Kind::FieldX9)->x[9] == 1);
    nxrt::config_set("pictest", "depth_of_field", "false");
    nxrt::config_set("pictest", "outlines", "false");
    CHECK(run(Kind::FieldX9)->x[9] == 0 && run(Kind::OutlineS0, 3)->v[0].f[0] == 0.0f);
    nxrt::config_set("pictest", "motion_blur", "true");
    CHECK(run(Kind::BlurX8)->x[8] == 1);
}

NXTEST(the_menu_rows_name_the_settings_that_are_read) {
    static constexpr pic::Rows r = pic::rows("pictest");
    const char* const keys[] = {"view_distance", "depth_of_field", "motion_blur", "outlines"};
    for (int i = 0; i < 4; i++) CHECK(!std::strcmp(r.toggles[i].key, keys[i]) && r.toggles[i].default_val);
    CHECK(!std::strcmp(r.choices[0].parent_key, r.toggles[0].key) && !std::strcmp(r.choices[0].options[0].value, "2"));
}

NXTEST(the_frame_wait_never_sleeps_past_the_frame) {
    using nxrt::monolith::frame::sleep_time;
    const float period = 1.0f / 60;
    for (float t = 0; t < 0.05f; t += 0.0001f) CHECK(sleep_time(period, 1, t) >= 0 && t + sleep_time(period, 1, t) <= std::max(t, period));
    CHECK(sleep_time(period, 1, NAN) == 0 && sleep_time(0, 1, 0) == 0 && sleep_time(1.0f, 1, 0) == 0);
}
