// SPDX-License-Identifier: GPL-3.0-or-later
// The settings menu's page for a game's own table of settings, drawn without a window and driven with the pad, the mouse and the keyboard.

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"
#include "nxrt/config.h"
#include "nxrt/setting_table.h"
#include "play/play_ui.h"
#include "test_framework.h"

NXTEST_GROUP(play_table)

namespace {
namespace play = nxrt::play;
namespace st = nxrt::settings;
namespace fs = std::filesystem;
using st::Kind;

class FakeHost final : public play::UiHost {
public:
    play::Settings settings_ = play::default_settings();
    play::Settings settings() const override { return settings_; }
    play::Settings factory() const override { return settings_; }
    void apply(const play::Settings&) override {}
    play::LiveStatus status() const override { return {}; }
    std::string settings_path() const override { return "test_settings.ini"; }
    void begin_capture() override {}
    bool capturing() const override { return false; }
    bool capture_result(play::InputId*) override { return false; }
    void cancel_capture() override {}
};

constexpr st::Group kGroups[] = {{"a", "First"}, {"b", "Second"}};
const st::Row kRows[] = {
    {"tonemap", st::hash_of("tonemap"), Kind::Switch, 0, false, 0, 1, "Tone mapping.", true},
    {"tonescale", st::hash_of("tonescale"), Kind::Number, 0, false, 0, 1e6f, "Scale.", false},
    {"itemOutlineColor", st::hash_of("itemOutlineColor"), Kind::Color3, 0, false, 0, 1e6f, "Colour.", false},
    {"vignetteOn", st::hash_of("vignetteOn"), Kind::Switch, 0, false, 0, 1, "Dark corners.", false},
    {"red_sclX", st::hash_of("red_sclX"), Kind::Number, 1, true, 0, 1e6f, "Set elsewhere.", false},
};

struct Ui {
    fs::path dir = fs::temp_directory_path() / ("nxrt_play_table_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    st::Table table{kRows, 5, kGroups, 2, "# n\n", "game", "table"};
    FakeHost host;
    Ui() {
        nxrt::config_clear();
        fs::create_directories(dir);
        std::ofstream(dir / "mine.txt") << "tonescale = 3\nred_sclX = 1\n";
        table.start({{1}, {1.5f}, {1, 0.5f, 0}, {0}, {1920}}, dir);
        st::set_table(&table);
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1280, 1400);
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        unsigned char* px = nullptr;
        int w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
        frames(2);
        key(ImGuiKey_GamepadL1);      // from the first tab back to the last
        frames(3);
    }
    ~Ui() {
        key(ImGuiKey_GamepadR1);      // the page remembers its tab
        st::set_table(nullptr);
        ImGui::DestroyContext();
        std::error_code ec;
        fs::remove_all(dir, ec);
        nxrt::config_clear();
    }
    void frames(int n) {
        for (int i = 0; i < n; ++i) {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(1280, 1400), ImGuiCond_Always);
            if (ImGui::Begin("Menu", nullptr, ImGuiWindowFlags_NoTitleBar)) play::draw_settings_page(host);
            ImGui::End();
            ImGui::Render();
        }
    }
    void key(ImGuiKey k, int times = 1) {
        for (int i = 0; i < times; ++i) {
            ImGui::GetIO().AddKeyEvent(k, true);
            frames(1);
            ImGui::GetIO().AddKeyEvent(k, false);
            frames(2);
        }
    }
    void type(const char* text) {
        ImGui::GetIO().AddInputCharactersUTF8(text);
        frames(2);
        key(ImGuiKey_Enter);
    }
    bool box() const { return ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) || ImGui::GetCurrentContext()->OpenPopupStack.Size > 0; }
};
// The rows with nothing changed: use, file, load, section, tonemap, tonescale, itemOutlineColor, vignetteOn. "Back to the game's values" comes
// after the third once something is changed.
constexpr int kFirstRow = 4;
}  // namespace

NXTEST(the_tab_is_there_only_with_a_table) {
    Ui ui;
    bool rows = false;
    for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) rows |= w->Active && std::strstr(w->Name, "rows_pane") && w->ContentSize.y > 200;
    CHECK(rows);
    CHECK_EQ(ui.table.change_count(), 0);
}

NXTEST(the_pad_switches_and_steps) {
    Ui ui;
    ui.key(ImGuiKey_GamepadDpadDown, kFirstRow);
    ui.key(ImGuiKey_GamepadFaceDown);
    CHECK(ui.table.change(0).on && ui.table.change(0).v[0] == 0.0f);
    ui.key(ImGuiKey_GamepadFaceDown);
    CHECK(!ui.table.change(0).on);                    // back at the game's value: no change
    ui.key(ImGuiKey_GamepadDpadDown);
    ui.key(ImGuiKey_GamepadDpadRight, 2);
    CHECK(ui.table.change(1).on && ui.table.change(1).v[0] == 1.7f);
    ui.key(ImGuiKey_GamepadDpadLeft, 2);
    CHECK(!ui.table.change(1).on);
    ui.key(ImGuiKey_GamepadDpadDown, 2);
    ui.key(ImGuiKey_GamepadDpadRight, 2);             // the game decides -> on -> off
    CHECK(ui.table.change(3).on && ui.table.change(3).v[0] == 0.0f);
    ui.key(ImGuiKey_GamepadDpadRight);
    CHECK_EQ(ui.table.change_count(), 0);
}

NXTEST(a_value_can_be_typed) {
    Ui ui;
    ui.key(ImGuiKey_DownArrow, kFirstRow + 1);
    ui.key(ImGuiKey_Enter);
    ui.frames(2);
    REQUIRE(ui.box());
    CHECK(ImGui::GetIO().WantTextInput);
    ui.type("0,25");
    CHECK(!ui.box());
    CHECK(ui.table.change(1).v[0] == 0.25f);
    ui.key(ImGuiKey_Enter);
    ui.frames(2);
    ui.type("abc");
    CHECK(ui.box());                                  // not taken
    CHECK(ui.table.change(1).v[0] == 0.25f);
    ui.key(ImGuiKey_Escape);
    ui.key(ImGuiKey_Escape);
    CHECK(!ui.box());
    CHECK(ui.table.change(1).v[0] == 0.25f);
}

NXTEST(the_pad_goes_back_to_the_games_value_in_the_box) {
    Ui ui;
    CHECK(ui.table.set(1, {9}));
    ui.frames(2);
    ui.key(ImGuiKey_GamepadDpadDown, kFirstRow + 2);
    ui.key(ImGuiKey_GamepadFaceDown);
    ui.frames(2);
    REQUIRE(ui.box());
    ui.key(ImGuiKey_GamepadDpadRight);
    ui.key(ImGuiKey_GamepadFaceDown);
    CHECK(!ui.box());
    CHECK(!ui.table.change(1).on);
}

NXTEST(a_colour_opens_into_its_parts) {
    Ui ui;
    ui.key(ImGuiKey_GamepadDpadDown, kFirstRow + 2);
    ui.key(ImGuiKey_GamepadFaceDown);
    ui.key(ImGuiKey_GamepadDpadDown, 2);
    ui.key(ImGuiKey_GamepadDpadRight);
    CHECK(ui.table.change(2).v[0] == 1.0f && ui.table.change(2).v[1] == 0.51f && ui.table.change(2).v[2] == 0.0f);
}

NXTEST(a_file_is_loaded_and_the_switch_hides_the_rest) {
    Ui ui;
    ui.key(ImGuiKey_GamepadDpadDown, 2);
    ui.key(ImGuiKey_GamepadFaceDown);
    CHECK(ui.table.change_count() == 1 && ui.table.change(1).v[0] == 3.0f);
}
