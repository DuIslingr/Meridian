// SPDX-License-Identifier: GPL-3.0-or-later
// The scene camera blocks the temporal upscaler reads (extras/temporal.h): both memory layouts are told apart by their data, and where the
// upscaler runs is a fact of the port.
#include <cmath>
#include <cstdint>
#include <cstring>

#include "extras/temporal.h"
#include "nxrt/config.h"
#include "nxrt/game.h"
#include "test_framework.h"

namespace {

constexpr uint32_t kW = 1920, kH = 1080;

struct Mat { double m[4][4] = {}; };   // [row][column]
Mat mul(const Mat& a, const Mat& b) {
    Mat o;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            for (int k = 0; k < 4; ++k) o.m[r][c] += a.m[r][k] * b.m[k][c];
    return o;
}
Mat view() {   // turned about y and moved
    Mat v;
    const double a = 0.4;
    v.m[0][0] = std::cos(a);  v.m[0][2] = std::sin(a);  v.m[0][3] = 3;
    v.m[1][1] = 1;            v.m[1][3] = -2;
    v.m[2][0] = -std::sin(a); v.m[2][2] = std::cos(a);  v.m[2][3] = 7;
    v.m[3][3] = 1;
    return v;
}
Mat projection() {
    Mat p;
    p.m[0][0] = 1.2; p.m[1][1] = 2.1; p.m[2][2] = -1.0; p.m[2][3] = -0.1; p.m[3][2] = -1.0;
    return p;
}
uint32_t bits(double d) {
    const float f = static_cast<float>(d);
    uint32_t w;
    std::memcpy(&w, &f, 4);
    return w;
}
float at(const uint32_t* w, int i) {
    float f;
    std::memcpy(&f, w + i, 4);
    return f;
}
// Halton(2, 3) of phase n, in NDC
double jx(uint32_t n) {
    double f = 1, r = 0;
    for (; n; n /= 2) { f /= 2; r += f * (n % 2); }
    return (2 * r - 1) / kW;
}

}  // namespace

NXTEST_GROUP(gfx_temporal_camera)

NXTEST(both_layouts_are_jittered) {
    const Mat v = view(), p = projection(), vp = mul(p, v);
    uint32_t rows[44] = {}, cols[68] = {};
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) {
            if (r < 3) rows[r * 4 + c] = bits(v.m[r][c]);
            rows[12 + r * 4 + c] = bits(p.m[r][c]);
            rows[28 + r * 4 + c] = bits(vp.m[r][c]);
            cols[c * 4 + r] = bits(vp.m[r][c]);
            cols[52 + c * 4 + r] = bits(v.m[r][c]);
        }
    // frame 8 is phase 9 of 16 in the row-major block and phase 1 of 8 in the other
    uint32_t a[44], b[68];
    std::memcpy(a, rows, sizeof a);
    std::memcpy(b, cols, sizeof b);
    CHECK(nxrt::extras::temporal_jitter_block(a, 44, kW, kH, 8));
    CHECK(nxrt::extras::temporal_jitter_block(b, 68, kW, kH, 8));
    CHECK(std::fabs(at(a, 12 + 2) - jx(9) * p.m[3][2]) < 1e-6);            // the projection's x row, z column
    CHECK(std::fabs(at(a, 28 + 3) - (vp.m[0][3] + jx(9) * vp.m[3][3])) < 1e-5);
    CHECK(std::fabs(at(b, 12 + 0) - (vp.m[0][3] + jx(1) * vp.m[3][3])) < 1e-5);
    // jittered already, or no camera: left alone
    uint32_t again[44];
    std::memcpy(again, a, sizeof a);
    CHECK(!nxrt::extras::temporal_jitter_block(again, 44, kW, kH, 9));
    CHECK(std::memcmp(again, a, sizeof a) == 0);
    rows[0] = bits(3.0);
    CHECK(!nxrt::extras::temporal_jitter_block(rows, 44, kW, kH, 8));
}

NXTEST(the_port_says_where_the_upscaler_runs) {
    namespace game = nxrt::game;
    const game::Info* before = game::current();
    game::Info port;
    game::set_current(&port);
    CHECK(nxrt::extras::temporal_at_tonemap());
    port.upscale_in_compute = true;
    CHECK(!nxrt::extras::temporal_at_tonemap());
    nxrt::config_set("upscale", "in_compute", "false");
    CHECK(nxrt::extras::temporal_at_tonemap());
    nxrt::config_set("upscale", "in_compute", "");
    game::set_current(before);
}
