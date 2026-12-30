// SPDX-License-Identifier: GPL-3.0-or-later
// Shadow sizes, frame rates above 60, texture limits, and the graphics-file page working on made-up game objects.
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>

#include "nxrt/monolith/fov.h"
#include "nxrt/monolith/frame_rate.h"
#include "nxrt/monolith/graphics_config.h"
#include "nxrt/monolith/in_between.h"
#include "nxrt/monolith/regions.h"
#include "nxrt/monolith/shadows.h"
#include "nxrt/monolith/textures.h"
#include "nxrt/monolith/wide.h"
#include "test_framework.h"

NXTEST_GROUP(addon_monolith_settings)

namespace {
namespace sh = nxrt::monolith::shadows;
namespace fr = nxrt::monolith::frame_rate;
namespace tx = nxrt::monolith::textures;
namespace gc = nxrt::monolith::graphics_config;
namespace ib = nxrt::monolith::in_between;
constexpr float kNan = std::numeric_limits<float>::quiet_NaN();
}  // namespace

NXTEST(regions_use_their_mutex) {
    auto c = std::make_unique<::Ctx>();
    const auto run = [&](uintptr_t reg, uint64_t v) { c->x[reg] = v; nxrt::monolith::regions::on_flags(c.get(), 0, reinterpret_cast<void*>(reg)); return c->x[reg]; };
    CHECK_EQ(run(9, 0x38), uint64_t{0x3a});
    CHECK_EQ(run(8, 0x38), uint64_t{0x3a});
    CHECK_EQ(run(9, 0x3a), uint64_t{0x3a});
    CHECK_EQ(run(9, 0x7), uint64_t{0x7});
}

NXTEST(shadow_sizes) {
    CHECK(sh::factor_of(1.7, 2) == 1.5f && sh::factor_of(9, 2) == 2.0f && sh::factor_of(0, 2) == 1.0f && sh::factor_of(kNan, 2) == 1.0f);
    CHECK(sh::factor_of(2, 1.5) == 1.5f);
    CHECK(sh::scaled(2048, 1.5f, 2048) == 3072 && sh::scaled(1024, 2, 2048) == 2048);
    CHECK(sh::scaled(0, 2, 2048) == 0 && sh::scaled(128, 2, 2048) == 128 && sh::scaled(3072, 2, 2048) == 3072);
    auto c = std::make_unique<::Ctx>();
    sh::g_factor = 1.5f;
    sh::g_most = 2048;
    sh::Place two{0, 2, 3, true}, one{0, 9, 0, false};
    c->x[2] = c->x[3] = 1024, c->x[9] = 2048, c->x[0] = 1024;
    sh::at_place(c.get(), 0, &two);
    sh::at_place(c.get(), 0, &one);
    CHECK(c->x[2] == 1536 && c->x[3] == 1536 && c->x[9] == 3072 && c->x[0] == 1024);
}

NXTEST(rates_for_a_limit) {
    CHECK_EQ(fr::rate_for_limit(-1, 120), 60);       // automatic
    CHECK_EQ(fr::rate_for_limit(30, 120), 60);
    CHECK_EQ(fr::rate_for_limit(60, 120), 60);
    CHECK_EQ(fr::rate_for_limit(75, 120), 90);
    CHECK_EQ(fr::rate_for_limit(90, 120), 90);
    CHECK_EQ(fr::rate_for_limit(120, 120), 120);
    CHECK_EQ(fr::rate_for_limit(0, 120), 120);       // none
    CHECK_EQ(fr::rate_for_limit(0, 90), 90);
    CHECK_EQ(fr::rate_for_limit(0, 60), 60);
    CHECK_EQ(fr::rate_for_limit(120, 0), 60);        // a game that stays at 60
}

NXTEST(what_counts_frames_keeps_its_speed) {
    CHECK(fr::ease(0.1f, 1.0f) == 0.1f && fr::ease(0.1f, 2.0f) == 0.1f && fr::ease(0.1f, kNan) == 0.1f && fr::ease(0.1f, 0.0f) == 0.1f);
    const float half = fr::ease(0.1f, 0.5f);
    CHECK(std::fabs((1 - half) * (1 - half) - 0.9f) < 1e-5f);
    const auto counted = [](float frames, int n) {
        fr::Tick t;
        int k = 0;
        for (int i = 0; i < n; ++i) k += t.next(frames);
        return k;
    };
    CHECK_EQ(counted(1.0f, 100), 100);
    CHECK_EQ(counted(2.0f, 100), 100);               // 30 fps
    CHECK_EQ(counted(0.5f, 100), 50);
    CHECK(std::abs(counted(2.0f / 3, 90) - 60) <= 1);
    CHECK_EQ(counted(kNan, 10), 10);
}

NXTEST(a_change_that_lasts) {
    CHECK(fr::part_of_rest(0.1f, 1.0f) == 0.1f && fr::part_of_rest(1.0f, 0.5f) == 1.0f && fr::part_of_rest(0.0f, 0.5f) == 0.0f);
    CHECK(fr::part_of_rest(0.5f, 0.0f) == 0.5f && fr::part_of_rest(kNan, 0.5f) != fr::part_of_rest(kNan, 0.5f));
    // Two seconds, at three rates: half of the way after half of the time, and there at the end.
    for (const float step : {1.0f, 0.5f, 0.25f}) {
        float at = 0.0f, left = 60.0f, half = 0.0f;
        while (left > 0.0f) {
            at += (1.0f - at) * fr::part_of_rest(left > 1.0f ? 1.0f / left : 1.0f, step);
            left -= step;
            if (left == 30.0f) half = at;
        }
        CHECK(std::fabs(half - 0.5f) < 0.02f && at > 0.999f);
    }
}

NXTEST(pictures_in_between_are_counted) {
    ib::Pictures p;
    CHECK(!p.more() && p.less() == 1.0f && p.longer() == 1.0f);
    int k = 2, asked = 0;
    const auto pick = [&] { ++asked; return k; };
    bool between = false;
    const auto next = [&] { return between = p.next(between, pick); };
    // As the game does it: every other picture.
    CHECK(next() && p.last() && p.part() == 1.0f);
    CHECK(!next() && p.phase() == 0 && p.part() == 0.5f && asked == 1);
    // A new number counts from the next step on, and lasts for whole steps.
    k = 4;
    CHECK(next() && !p.more());
    CHECK(!next() && p.more() && p.per_step() == 4 && p.less() == 0.5f && p.longer() == 2.0f && p.part() == 0.25f);
    const uint32_t step = p.step();
    k = 3;
    CHECK(next() && p.phase() == 1 && !p.last() && p.part() == 0.5f);
    CHECK(next() && p.phase() == 2 && p.part() == 0.75f && p.step() == step);
    CHECK(next() && p.last() && p.part() == 1.0f && p.per_step() == 4);
    CHECK(!next() && p.per_step() == 3 && p.step() == step + 1);
    // The game's flag wins: when it says that a step was drawn, a picture in between follows, whatever was counted.
    CHECK(next() && p.phase() == 1);
    between = false;
    CHECK(next() && p.phase() == 1);
    // A picture in between where a step was counted: the next one is a step.
    CHECK(next() && !next() && p.phase() == 0);
    between = true;
    CHECK(!next() && p.phase() == 0);
    k = 99;
    while (next()) {}
    CHECK(p.per_step() == 8);
    p.off();
    CHECK(!p.more() && p.phase() == 0);
}

NXTEST(too_many_pictures_for_the_machine) {
    constexpr double kStep = 1.0 / 30.0;
    double now = 100.0;
    ib::Governor g;
    int k = 0;
    const auto steps = [&](int n, double took) { for (int i = 0; i < n; ++i) k = g.pick(4, now += took); };
    steps(600, kStep);
    CHECK(k == 4);
    steps(1, 3.0);              // a loading screen
    steps(23, kStep);
    steps(3, kStep * 1.5);      // a hitch
    steps(60, kStep);
    CHECK(k == 4);
    steps(48, kStep * 1.3);     // too slow for good
    CHECK(k < 4 && k >= 2);
    steps(200, kStep * 1.3);
    CHECK(k == 2);              // the game's own 60 is the least
    // Fast again: back up one at a time, after the wait.
    steps(30 * 200, kStep);
    CHECK(k == 4);
    CHECK(g.pick(2, now += kStep) == 2 && g.pick(4, now += kStep) == 4);   // a cutscene ends: at once
    // Four are always too many here, three are not: it stays at three most of the time and tries four less and less often.
    ib::Governor h;
    int fours = 0, all = 30 * 600;
    k = 4;
    for (int i = 0; i < all; ++i) { k = h.pick(4, now += k == 4 ? kStep * 1.3 : kStep); fours += k == 4; }
    CHECK(fours < all / 20);
}

NXTEST(places_between_two_steps) {
    CHECK(ib::mix(0, 1, 4, 0.25f) == 0.5f && ib::mix(0, 1, 4, 0.5f) == 1.0f && ib::mix(0, 1, 4, 0.75f) == 2.5f && ib::mix(0, 1, 4, 1) == 4.0f);
    // Over the seam of a circle, the short way.
    const float a = ib::mix_angle(3.1f, -3.1f, -3.0f, 0.25f);
    CHECK(std::fabs(std::fabs(a) - 3.1415926f) < 0.01f);
    float p[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, m[16], c[16], out[16];
    const auto turned = [&](float* to, float angle, float x, float size) {
        std::copy(p, p + 16, to);
        to[0] = to[5] = std::cos(angle) * size, to[1] = std::sin(angle) * size, to[4] = -to[1], to[10] = size, to[12] = x;
    };
    turned(m, 0.6f, 10, 1);
    turned(c, 1.2f, 20, 2);
    ib::mix_matrix(out, p, m, c, 0.25f);
    CHECK(out[12] == 5.0f && out[15] == 1.0f && std::fabs(std::hypot(out[0], out[1]) - 1.0f) < 1e-5f && std::fabs(std::atan2(out[1], out[0]) - 0.3f) < 1e-4f);
    ib::mix_matrix(out, p, m, c, 0.75f);
    CHECK(out[12] == 15.0f && std::fabs(std::hypot(out[0], out[1]) - 1.5f) < 1e-5f);
    ib::mix_matrix(out, p, m, c, 1.0f);
    for (int i = 0; i < 16; ++i) CHECK(std::fabs(out[i] - c[i]) < 1e-5f);
    std::fill(m, m + 12, 0.0f);         // something shrunk to nothing
    ib::mix_matrix(out, p, m, c, 0.5f);
    for (const float f : out) CHECK(std::isfinite(f));
    ib::mix_matrix(p, p, c, c, 0.5f);   // into the place it comes from
    CHECK(p[12] == 20.0f);
}

NXTEST(notes_last_for_a_step) {
    ib::Notes<int> n;
    int v = 0;
    CHECK(!n.get(0x1000, 1, v));
    n.put(0x1000, 1, 7);
    CHECK(n.get(0x1000, 1, v) && v == 7 && !n.get(0x1000, 2, v));
    n.drop(0x1000);
    CHECK(!n.get(0x1000, 1, v));
    for (uint64_t i = 0; i < 4000; ++i) n.put(0x10000 + i * 0x940, 5, 1);       // objects that are gone later
    for (uint32_t s = 100; s < 103; ++s)
        for (uint64_t i = 0; i < 200; ++i) n.put(0x9000000 + i * 0x940, s, 1);
    CHECK(n.size() < 1500);
}

NXTEST(texture_budget) {
    alignas(8) uint8_t streamer[0x400] = {};
    auto c = std::make_unique<::Ctx>();
    const auto ask = [&](uint32_t limit, uint32_t used) {
        std::memcpy(streamer + 0x3e4, &limit, 4);
        std::memcpy(streamer + 0x3e8, &used, 4);
        c->x[0] = reinterpret_cast<uint64_t>(streamer);
        CHECK_EQ(tx::on_budget(c.get(), 0, nullptr), 1);
        return c->x[0];
    };
    tx::g_limit = 1000;
    CHECK(ask(10, 11) == 1 && ask(10, 1000) == 1 && ask(10, 1001) == 0);
    CHECK(ask(5000, 4000) == 1 && ask(5000, 5001) == 0);
    c->x[1] = 0;
    CHECK(tx::on_room(c.get(), 0, nullptr) == 0 && c->x[1] == 1);
}

namespace {
using nxrt::settings::Kind;
constexpr nxrt::settings::Group kGroups[] = {{"a", "a"}};
const nxrt::settings::Row kRows[] = {
    {"glow", nxrt::settings::hash_of("glow"), Kind::Switch, 0, false, 0, 1, "", true},
    {"sharp", nxrt::settings::hash_of("sharp"), Kind::Number, 0, false, 0, 100, "", false},
    {"table", nxrt::settings::hash_of("table"), Kind::Whole, 0, false, 0, 100, "", false},
};
constexpr gc::Place kWithManager[] = {
    {gc::In::View, 0x10, gc::As::Byte, gc::When::OffOnly}, {gc::In::View, 0x14, gc::As::Float, gc::When::Always}, {gc::In::Manager, 0x8, gc::As::Int, gc::When::Always}};
constexpr gc::Place kWithout[] = {
    {gc::In::View, 0x10, gc::As::Byte, gc::When::OffOnly}, {gc::In::View, 0x14, gc::As::Float, gc::When::Always}, {gc::In::None, 0, gc::As::Int, gc::When::Always}};

struct Game {
    alignas(8) uint8_t renderer[0x200] = {}, manager[0x100] = {}, view[2][0x40] = {};
    static void put(uint8_t* p, const void* v, size_t n) { std::memcpy(p, v, n); }
    static float f(const uint8_t* p) { float v; std::memcpy(&v, p, 4); return v; }
    static int32_t i(const uint8_t* p) { int32_t v; std::memcpy(&v, p, 4); return v; }
    void link(uint8_t* r, uint32_t at, uint8_t* to) { std::memcpy(r + at, &to, 8); }
};
// A settings file, and so a graphics_config folder, of this test alone; the file of before is named again afterwards.
struct OwnSettings {
    std::string before = nxrt::config_file_path();
    std::filesystem::path dir = std::filesystem::temp_directory_path() / nxtest::own_name("nxrt_monolith_settings");
    OwnSettings() {
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        nxrt::config_load_file((dir / "nxrt.ini").string().c_str());
    }
    ~OwnSettings() {
        nxrt::config_load_file(before.c_str());
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};
void use(const gc::Layout& l) {     // what install() does, without hooks
    gc::g_layout = &l;
    delete gc::g_s;
    gc::g_s = new gc::State(l);
}
}  // namespace

NXTEST(graphics_page_with_a_manager) {
    const OwnSettings own;
    static constexpr gc::Layout l = {.section = "gctest", .rows = kRows, .places = kWithManager, .count = 3, .groups = kGroups, .group_count = 1, .note = "# t\n",
                                     .manager = 0x70, .view = 0x80, .views = 0x1a0, .read = 1, .read_has_manager = false, .new_view = 1, .new_view_reg = 19,
                                     .new_view_offset = 0x30, .prepare = 1, .after_scene = 1, .after_scene_view = 0};
    use(l);
    Game g;
    const float sharp = 2.5f, scene = 7.0f;
    const int32_t whole = 3;
    g.manager[0x80 + 0x10] = 1;
    Game::put(g.manager + 0x80 + 0x14, &sharp, 4);
    Game::put(g.manager + 0x8, &whole, 4);
    g.link(g.renderer, 0x70, g.manager);
    auto c = std::make_unique<::Ctx>();
    c->x[19] = reinterpret_cast<uint64_t>(g.renderer);
    gc::on_read(c.get(), 0, nullptr);
    auto& t = gc::g_s->table;
    REQUIRE(t.ready());
    CHECK(t.game_value(0)[0] == 1 && t.game_value(1)[0] == 2.5f && t.game_value(2)[0] == 3);

    std::memcpy(g.view[0], g.manager + 0x80, 0x40);     // the game makes a view
    g.link(g.renderer, 0x1a0, g.view[0]);
    c->x[0] = c->x[19], c->x[1] = 0, c->x[20] = 0;
    const auto frame = [&] {
        gc::on_prepare(c.get(), 0, nullptr);
        Game::put(g.view[0] + 0x14, &scene, 4);          // the scene has its own value
        gc::after_scene(c.get(), 0, nullptr);
    };
    frame();
    CHECK(Game::f(g.view[0] + 0x14) == 7.0f && g.view[0][0x10] == 1);
    CHECK(t.set(0, {0}) && t.set(1, {9}) && t.set(2, {5}));
    frame();
    CHECK(Game::f(g.view[0] + 0x14) == 9.0f && g.view[0][0x10] == 0 && Game::i(g.manager + 8) == 5);
    CHECK(g.manager[0x80 + 0x10] == 1);                  // new views still get the effect's buffers
    CHECK(t.reset_all());
    frame();
    CHECK(Game::f(g.view[0] + 0x14) == 7.0f && g.view[0][0x10] == 1 && Game::i(g.manager + 8) == 3 && Game::f(g.manager + 0x80 + 0x14) == 2.5f);
}

NXTEST(graphics_page_of_the_older_engine) {
    const OwnSettings own;
    static constexpr gc::Layout l = {.section = "gctest", .rows = kRows, .places = kWithout, .count = 3, .groups = kGroups, .group_count = 1, .note = "# t\n",
                                     .manager = 0, .view = 0, .views = 0x128, .read = 1, .read_has_manager = false, .new_view = 0, .new_view_reg = 0,
                                     .new_view_offset = 0, .prepare = 0, .after_scene = 1, .after_scene_view = 0x30};
    use(l);
    Game g;
    const float sharp = 2.5f, other = 4.0f;
    g.view[0][0x10] = g.view[1][0x10] = 1;
    Game::put(g.view[0] + 0x14, &sharp, 4);
    Game::put(g.view[1] + 0x14, &other, 4);
    g.link(g.renderer, 0x128, g.view[0]);
    g.link(g.renderer, 0x130, g.view[1]);
    auto c = std::make_unique<::Ctx>();
    c->x[19] = reinterpret_cast<uint64_t>(g.renderer);
    gc::on_read(c.get(), 0, nullptr);
    auto& t = gc::g_s->table;
    CHECK(t.game_value(1)[0] == 2.5f);
    const auto frame = [&] {
        for (uint32_t v : {0u, 1u}) {
            Game::put(g.renderer + 0x30, &v, 4);
            gc::after_scene(c.get(), 0, nullptr);
        }
    };
    CHECK(t.set(0, {0}) && t.set(1, {9}));
    frame();
    for (const auto& v : g.view) CHECK(Game::f(v + 0x14) == 9.0f && v[0x10] == 0);
    CHECK(t.reset_all());
    frame();
    CHECK(Game::f(g.view[0] + 0x14) == 2.5f && Game::f(g.view[1] + 0x14) == 4.0f && g.view[0][0x10] == 1);
    const uint32_t far = 99;                             // a number that is no view
    Game::put(g.renderer + 0x30, &far, 4);
    gc::after_scene(c.get(), 0, nullptr);
    nxrt::settings::set_table(nullptr);
}

NXTEST(field_of_view) {
    namespace fov = nxrt::monolith::fov;
    CHECK(fov::factor_of(1.5) == 1.5f && fov::factor_of(0.5) == 1.0f && fov::factor_of(9) == 2.0f && fov::factor_of(kNan) == 1.0f);
    CHECK(fov::widened(40, 1) == 40.0f && fov::widened(0, 1.5f) == 0.0f && fov::widened(-5, 1.5f) == -5.0f && fov::widened(150, 1.5f) == 150.0f);
    CHECK(std::isnan(fov::widened(static_cast<float>(kNan), 1.5f)));
    CHECK(std::fabs(fov::widened(90, 1.2f) - 2 * std::atan(1.2) * 180 / 3.14159265) < 1e-3);
    CHECK(fov::widened(40, 1.5f) > 57.2f && fov::widened(40, 1.5f) < 57.4f);         // tan(20 degrees) x 1.5
    CHECK(fov::widened(109, 2) == fov::kWidest);
    // Only the lane with the angle changes, and what was stored is never the input of the next frame.
    auto c = std::make_unique<::Ctx>();
    nxrt::config_set("fovtest", "field_of_view", "1.5");
    fov::g_section = "fovtest";
    c->v[0].f[0] = 40;
    c->v[0].f[1] = 7;
    fov::at_place(c.get(), 0, nullptr);
    CHECK(c->v[0].f[0] > 57 && c->v[0].f[1] == 7.0f);
    nxrt::config_set("fovtest", "field_of_view", "1");         // live
    c->v[0].f[0] = 40;
    fov::at_place(c.get(), 0, nullptr);
    CHECK(c->v[0].f[0] == 40.0f);
}

NXTEST(picture_shape) {
    namespace wide = nxrt::monolith::wide;
    CHECK(wide::shape_of("off", 3440, 1440) == 0 && wide::shape_of("", 3440, 1440) == 0 && wide::shape_of("nonsense", 0, 0) == 0);
    CHECK(std::fabs(wide::shape_of("21:9", 0, 0) - 43.0 / 18) < 1e-9 && std::fabs(wide::shape_of("32:9", 0, 0) - 32.0 / 9) < 1e-9);
    CHECK(std::fabs(wide::shape_of("auto", 2560, 1080) - 2560.0 / 1080) < 1e-9 && std::fabs(wide::shape_of("24:10", 0, 0) - 2.4) < 1e-9);
    CHECK(wide::shape_of("auto", 1920, 1080) == 0 && wide::shape_of("auto", 1920, 1200) == 0 && wide::shape_of("auto", 0, 0) == 0);    // never narrower
    CHECK(wide::shape_of("9:0", 0, 0) == 0 && wide::shape_of("100:1", 0, 0) == wide::kWidest && wide::shape_of("nan", 0, 0) == 0);

    struct Off {                                               // the shape is the whole process's
        ~Off() { nxrt::monolith::wide::set_shape(0); }
    } off;
    wide::set_shape(32.0 / 9);
    CHECK(wide::narrower() == 0.5f && std::fabs(nxrt::nvn::picture_aspect() - 32.0 / 9) < 1e-9);
    auto c = std::make_unique<::Ctx>();
    auto put = [&](int r, const void* p) { c->x[r] = reinterpret_cast<uintptr_t>(p); };

    // Cameras: the scene's, but not one of another shape.
    static constexpr uint16_t matrices[] = {0x10, 0x60};
    wide::g_places = {};
    wide::g_places.camera_reg = 3;
    wide::g_places.matrices = matrices;
    wide::g_places.matrix_count = 2;
    wide::g_places.picture_file = 8;
    c->v[3].f[0] = 16.0f / 9;
    wide::at_camera(c.get(), 0, nullptr);
    CHECK(std::fabs(c->v[3].f[0] - 32.0f / 9) < 1e-5f);
    c->v[3].f[0] = 1.0f;
    wide::at_camera(c.get(), 0, nullptr);
    CHECK(c->v[3].f[0] == 1.0f);
    c->v[0].f[0] = 0.4f;
    wide::at_culling(c.get(), 0, nullptr);
    CHECK(c->v[0].f[0] == 0.8f);
    float m[16];
    std::fill(std::begin(m), std::end(m), 2.0f);
    wide::narrow_columns(m, 0.5f);
    for (int i = 0; i < 16; ++i) CHECK(m[i] == (i % 4 ? 2.0f : 1.0f));

    // Pieces: a small one moves towards the middle, a fade stays as wide as the picture, a picture or a map keeps its shape.
    const wide::Row where{0x10, 8, 19};
    alignas(8) unsigned char file[0x80] = {'L', 'A', 'H', 'D'};
    const uint32_t part = 0x30, list = 0x20;
    const float large = 1280, small = 32;
    std::memcpy(file + 0x2c, &part, 4);
    std::memcpy(file + part + 0x18, &list, 4);
    uint64_t piece[2] = {0, 0};
    put(19, piece);
    auto run = [&](float scale, float slant, float at) {
        float row[8] = {scale, slant, 0, at};
        put(8, row);
        wide::at_row(c.get(), 0x10, const_cast<wide::Row*>(&where));
        return std::array<float, 3>{row[0], row[1], row[3]};
    };
    using A = std::array<float, 3>;
    CHECK((run(0.25f, 0.5f, -1) == A{0.125f, 0.25f, -0.5f}));
    CHECK((run(2, 0, -1) == A{2, 0, -1}) && (run(-2, 0, 1) == A{-2, 0, 1}));               // also mirrored
    CHECK((run(1.5f, 0, -1) == A{0.75f, 0, -0.5f}));                                      // does not reach the right side
    CHECK((run(4, 0, -2) == A{2, 0, -1}));
    piece[1] = reinterpret_cast<uintptr_t>(file);
    std::memcpy(file + part + list, &large, 4);
    CHECK(wide::picture_width(c->x[19]) == 1280.0f && (run(2, 0, -1) == A{1, 0, -0.5f}));
    std::memcpy(file + part + list, &small, 4);
    CHECK((run(2, 0, -1) == A{2, 0, -1}));
    file[0] = 'X';                                                                        // not that kind of file
    CHECK(wide::picture_width(c->x[19]) == 0.0f);

    // A mask: its part of the screen and the way back to it go together, and one across the screen stays as it is.
    float clip[4] = {320, 100, 640, 50}, back[8] = {1, 1, 1, 1, 1, 1, 1, 1};
    wide::narrow_clip(clip, 1280, 0.5f);
    CHECK(clip[0] == 480 && clip[1] == 100 && clip[2] == 320 && clip[3] == 50);
    put(0, back);
    wide::at_mask(c.get(), 0, nullptr);
    CHECK(back[0] == 2 && back[1] == 1 && back[3] == 1 && back[4] == 2 && back[5] == 1);
    float whole[4] = {0, 0, 1280, 720};
    wide::narrow_clip(whole, 1280, 0.5f);
    wide::at_mask(c.get(), 0, nullptr);
    CHECK(whole[0] == 0 && whole[2] == 1280 && back[0] == 2);

    float scene[4] = {1, 1, 0.25f, 0.25f};                                                // scale, offset
    put(2, scene);
    wide::at_save_picture(c.get(), 0, nullptr);
    CHECK(scene[0] == 0.5f && scene[1] == 1 && scene[2] == 0.5f && scene[3] == 0.25f);

    // The mouse: the menus are in the middle, as high as the picture.
    float w = 0, h = 0;
    nxrt::nvn::menu_area(3200, 900, &w, &h);
    CHECK(std::fabs(w - 1600) < 0.01f && std::fabs(h - 900) < 0.01f);
    nxrt::nvn::menu_area(1600, 900, &w, &h);                                              // 32:9 in a 16:9 window
    CHECK(std::fabs(w - 800) < 0.01f && std::fabs(h - 450) < 0.01f);

    wide::set_shape(0);                                                                   // off: nothing is touched
    CHECK(nxrt::nvn::picture_aspect() == 0 && (run(0.25f, 0.5f, -1) == A{0.25f, 0.5f, -1}));
    nxrt::nvn::menu_area(3200, 900, &w, &h);
    CHECK(std::fabs(w - 1600) < 0.01f && std::fabs(h - 900) < 0.01f);
    scene[0] = 1;
    wide::at_save_picture(c.get(), 0, nullptr);
    CHECK(scene[0] == 1);
}
