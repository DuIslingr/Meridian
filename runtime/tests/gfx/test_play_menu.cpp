// SPDX-License-Identifier: GPL-3.0-or-later
// Settings page: options a game has no use for are left out (game::Info::menu_hide), a change also reaches the main ini's key that overrides
// controls.ini, the stick settings, and the choice of the output device. No window and no graphics device.
#include <SDL3/SDL_hints.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "audio_device_pick.h"
#include "play/play_ini_sync.h"
#include "play/play_ui.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "nxrt/audio_sink.h"
#include "nxrt/config.h"
#include "nxrt/game.h"
#include "nxrt/stick.h"
#include "test_framework.h"

#ifndef _WIN32
namespace nxrt::audio { void ensure_sdl_audio_sink_registered(); }
#endif

NXTEST_GROUP(play_menu)

namespace {
namespace play = nxrt::play;
namespace game = nxrt::game;

class FakeHost final : public play::UiHost {
public:
    play::Settings settings_ = play::default_settings();
    play::LiveStatus status_;
    int applies = 0;
    play::Settings settings() const override { return settings_; }
    play::Settings factory() const override { return play::default_settings(); }
    void apply(const play::Settings&) override { applies++; }
    play::LiveStatus status() const override { return status_; }
    std::string settings_path() const override { return "test_settings.ini"; }
    void begin_capture() override {}
    bool capturing() const override { return false; }
    bool capture_result(play::InputId*) override { return false; }
    void cancel_capture() override {}
};

struct Headless {
    Headless() {
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1280, 720);
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;   // or ImGui drops the R1 presses below
        unsigned char* px = nullptr;
        int w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    }
    ~Headless() { ImGui::DestroyContext(); }
};

void frame(play::UiHost& host) {
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(1000, 640), ImGuiCond_Always);
    if (ImGui::Begin("Controls")) play::draw_settings_page(host);
    ImGui::End();
    ImGui::Render();
}

// The height of the rows on each tab, in tab order: display, graphics, audio, controls, gameplay, overlay. Leaves the page on the first tab.
std::vector<float> tab_heights(play::UiHost& host, uint32_t hide, int max_fps = 0, const play::GameDefaults* own = nullptr) {
    static game::Info info;
    info = game::Info{};
    info.menu_hide = hide;
    info.present_interval_hz = 60;
    info.max_fps = max_fps;
    info.play_defaults = own;
    const game::Info* before = game::current();
    game::set_current(&info);
    std::vector<float> out;
    for (int tab = 0; tab < 6; ++tab) {
        for (int i = 0; i < 3; ++i) frame(host);
        float h = -1;
        for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
            if (w->Active && std::strstr(w->Name, "rows_pane")) h = std::max(h, w->ContentSize.y);
        out.push_back(h);
        ImGui::GetIO().AddKeyEvent(ImGuiKey_GamepadR1, true);
        frame(host);
        ImGui::GetIO().AddKeyEvent(ImGuiKey_GamepadR1, false);
        frame(host);
    }
    game::set_current(before);
    return out;
}

std::string joined(const std::vector<play::IniChange>& v) {
    std::string s;
    for (const auto& c : v) s += std::string(c.section) + "." + c.key + "=" + c.value + ";";
    return s;
}

void shape(int* x, int* y, float dz, float outer, int cx = 0, int cy = 0) { nxrt::condition_stick(x, y, cx, cy, dz, outer); }
}  // namespace

NXTEST(hidden_options_take_no_room) {
    Headless ui;
    FakeHost host;
    host.status_.refresh_hz = 120.0f;
    const auto all = tab_heights(host, 0);
    const auto xc3 = tab_heights(host, game::kHideUltrawide | game::kHidePrompts | game::kHideMouseCamera | game::kHideFpsAbovePace);
    std::printf("    display %.0f -> %.0f, graphics %.0f -> %.0f, audio %.0f -> %.0f, controls %.0f -> %.0f\n", all[0], xc3[0], all[1], xc3[1], all[2], xc3[2],
                all[3], xc3[3]);
    for (int i = 0; i < 4; ++i) CHECK(all[static_cast<size_t>(i)] > 100);   // each tab was reached
    CHECK(xc3[0] < all[0] - 50);   // ultrawide, the display's VRR cap
    CHECK_EQ(xc3[1], all[1]);      // graphics: nothing to hide
    CHECK_EQ(xc3[2], all[2]);      // audio: nothing to hide
    CHECK(xc3[3] < all[3] - 100);  // prompts, confirm button, mouse camera
    CHECK_EQ(host.applies, 0);
}

NXTEST(limits_above_60_are_offered_when_the_game_can_run_them) {
    nxrt::config_clear();
    Headless ui;
    FakeHost host;
    host.status_.refresh_hz = 120.0f;       // the display's VRR cap, 116, is a row of its own
    const float at_60 = tab_heights(host, game::kHideFpsAbovePace)[0];
    const float at_120 = tab_heights(host, game::kHideFpsAbovePace, 120)[0];
    CHECK(at_120 > at_60 + 20);
    nxrt::config_set("play", "max_fps", "60");      // turned off in the ini
    const float turned_off = tab_heights(host, game::kHideFpsAbovePace, 120)[0];
    CHECK_EQ(turned_off, at_60);
    nxrt::config_clear();
}

NXTEST(a_games_own_settings_show_under_their_switch) {
    nxrt::config_clear();
    Headless ui;
    FakeHost host;
    static constexpr play::GameToggle toggle[] = {{.id = "far", .section = "game", .key = "far", .default_val = true, .label_en = "Far", .experimental = false}};
    static constexpr play::GameChoiceOption values[] = {{"2", "2x", "2x"}, {"3", "3x", "3x"}};
    static constexpr play::GameChoice choice[] = {{.id = "how_far", .section = "game", .key = "how_far", .parent_key = "far", .label_en = "How far", .options = values, .option_count = 2}};
    static constexpr play::GameDefaults defaults = {.toggles = toggle, .toggle_count = 1, .choices = choice, .choice_count = 1};
    const float none = tab_heights(host, 0)[4];
    const float on = tab_heights(host, 0, 0, &defaults)[4];
    nxrt::config_set("game", "far", "false");
    const float off = tab_heights(host, 0, 0, &defaults)[4];
    std::printf("    gameplay tab: %.0f, with the switch %.0f, switched off %.0f\n", none, on, off);
    CHECK(off > none + 20);     // the switch
    CHECK(on > off + 20);       // and its value while it is on
    static constexpr play::GameChoice own[] = {{.id = "how_fine", .section = "game", .key = "how_fine", .label_en = "How fine", .options = values, .option_count = 2}};
    static constexpr play::GameDefaults with_own = {.toggles = toggle, .toggle_count = 1, .choices = own, .choice_count = 1};
    CHECK(tab_heights(host, 0, 0, &with_own)[4] > off + 20);    // a value without a switch is there all the time
    static constexpr play::GameSlider slider[] = {{.id = "size", .section = "game", .key = "size", .min = 70, .max = 140, .default_val = 100, .format = "%d%%", .label_en = "Size"}};
    static constexpr play::GameDefaults only_slider = {.sliders = slider, .slider_count = 1};
    CHECK(tab_heights(host, 0, 0, &only_slider)[4] > none + 20);    // a slider alone makes the group too
    nxrt::config_clear();
}

NXTEST(a_change_reaches_the_overriding_key) {
    nxrt::config_clear();
    play::Settings a = play::default_settings();
    a.display.vsync = false;
    a.extras.upscale.mode = nxrt::extras::UpscaleMode::Fsr3;
    play::Settings b = a;
    b.display.vsync = true;
    b.display.width = 1920;
    b.display.height = 1080;
    b.extras.upscale.mode = nxrt::extras::UpscaleMode::Nis;
    b.extras.upscale.sharpness = 0.55;
    CHECK_EQ(joined(play::ini_changes(a, b)), std::string());   // no key set: controls.ini decides
    nxrt::config_set("gfx", "present_mode", "mailbox");
    nxrt::config_set("gfx", "window_width", "3840");
    nxrt::config_set("gfx", "window_height", "2160");
    nxrt::config_set("upscale", "mode", "fsr3");
    nxrt::config_set("upscale", "sharpness", "0.25");
    CHECK_EQ(joined(play::ini_changes(a, a)), std::string());   // nothing changed: nothing written
    CHECK_EQ(joined(play::ini_changes(a, b)),
             std::string("gfx.present_mode=fifo;gfx.window_width=1920;gfx.window_height=1080;upscale.mode=nis;upscale.sharpness=0.55;"));
    play::Settings c = b;
    c.display.vsync = false;
    c.display.width = c.display.height = 0;
    CHECK_EQ(joined(play::ini_changes(b, c)), std::string("gfx.present_mode=immediate;gfx.window_width=0;gfx.window_height=0;"));
    nxrt::config_clear();
}

NXTEST(the_page_shows_what_the_ini_puts_in_force) {
    nxrt::config_clear();
    play::DisplaySettings d;
    d.vsync = true;
    d.width = d.height = 0;
    play::show_ini_values(&d);
    CHECK(d.vsync);
    CHECK_EQ(d.width, 0);
    nxrt::config_set("gfx", "present_mode", "mailbox");
    nxrt::config_set("gfx", "window_width", "2560");
    nxrt::config_set("gfx", "window_height", "1440");
    play::show_ini_values(&d);
    CHECK(!d.vsync);
    CHECK_EQ(d.width, 2560);
    CHECK_EQ(d.height, 1440);
    nxrt::config_set("gfx", "present_mode", "fifo_relaxed");
    play::show_ini_values(&d);
    CHECK(d.vsync);
    nxrt::config_clear();
}

NXTEST(stick_dead_zone_outer_range_and_centre) {
    int x = 2000, y = 1000;
    shape(&x, &y, 0.1f, 1.0f);
    CHECK_EQ(x, 0);
    CHECK_EQ(y, 0);
    x = 32767, y = 0;
    shape(&x, &y, 0.1f, 1.0f);
    CHECK_EQ(x, 32767);
    // a stick that only reaches 0.9: short of full with the default, full with the outer range at 0.9
    x = 0, y = 29490;
    shape(&x, &y, 0.1f, 1.0f);
    CHECK(y > 28000 && y < 29490);
    x = 0, y = 29491;
    shape(&x, &y, 0.1f, 0.9f);
    CHECK_EQ(y, 32767);
    // a stick that rests at (6000, -3000) is still in the middle there, and leans without the centre
    x = 6000, y = -3000;
    shape(&x, &y, 0.1f, 1.0f);
    CHECK(x > 0);
    x = 6000, y = -3000;
    shape(&x, &y, 0.0f, 1.0f, 6000, -3000);
    CHECK_EQ(x, 0);
    CHECK_EQ(y, 0);
    x = -32767, y = 0;
    shape(&x, &y, 0.1f, 1.0f, 6000, 0);
    CHECK_EQ(x, -32767);
}

NXTEST(output_device_by_name) {
    const std::vector<std::string> names = {"Navi 31 HDMI/DP Audio", "USB Headset", "USB Headset Pro"};
    CHECK(nxrt::audio::is_default_device(""));
    CHECK(nxrt::audio::is_default_device("Default"));
    CHECK_EQ(nxrt::audio::pick_device(names, "USB Headset Pro"), 2);
    CHECK_EQ(nxrt::audio::pick_device(names, "headset"), 1);
    CHECK_EQ(nxrt::audio::pick_device(names, "Speakers"), -1);
}

// A sink on a named device opens again when that is unplugged; the default device that stood in gives way when it is back.
NXTEST(output_device_unplugged_and_back) {
    const std::vector<std::string> with = {"HDMI", "USB Headset"}, without = {"HDMI"};
    CHECK(!nxrt::audio::chosen_device_moved(with, "headset", false, true));
    CHECK(nxrt::audio::chosen_device_moved(without, "headset", false, false));
    CHECK(!nxrt::audio::chosen_device_moved(without, "headset", true, false));
    CHECK(nxrt::audio::chosen_device_moved(with, "headset", true, false));
    CHECK(!nxrt::audio::chosen_device_moved(with, "default", true, false));
}

#ifndef _WIN32   // Windows plays through XAudio2 (test_svc_xaudio2.cpp)
NXTEST(output_devices_are_listed_and_a_missing_one_falls_back) {
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");   // no sound
    nxrt::audio::ensure_sdl_audio_sink_registered();
    const auto list = nxrt::audio::list_output_devices();
    for (const auto& d : list) std::printf("    device: %s\n", d.name.c_str());
    CHECK(!list.empty());
    auto sink = nxrt::audio::make_xaudio2_sink();
    REQUIRE(sink != nullptr);
    nxrt::config_set("audio", "device", "no such device");
    CHECK(sink->open(48000, 2));
    sink->close();
    if (!list.empty()) {
        nxrt::config_set("audio", "device", list[0].name.c_str());
        CHECK(sink->open(48000, 2));
        sink->close();
    }
    nxrt::config_clear();
}
#endif
