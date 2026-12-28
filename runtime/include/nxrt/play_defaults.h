// SPDX-License-Identifier: GPL-3.0-or-later
// What a game adds to the settings menu (nxrt/game.h Info::play_defaults): its factory settings and its own rows. Public, because a game's
// source is compiled on the player's machine against runtime-src/include alone.
#pragma once

namespace nxrt::play {

struct GameDefaultAddition;   // src/gfx/play/play_types.h
struct GameDefaultChange;
struct GameVocabulary;

// A live boolean nxrt.ini toggle contributed by the title layer to the F1 Gameplay / Extras tab.
struct GameToggle {
    const char* id = nullptr;             // unique ImGui widget id ("party_sw")
    const char* section = nullptr;        // nxrt.ini section ("xc2")
    const char* key = nullptr;            // nxrt.ini key ("party_switch")
    bool default_val = false;             // fallback when key is absent
    const char* label_zh = nullptr;       // Chinese row label (UTF-8)
    const char* label_en = nullptr;       // English row label (UTF-8)
    const char* desc_zh = nullptr;        // Chinese description (UTF-8)
    const char* desc_en = nullptr;        // English description (UTF-8)
    const char* on_notice_zh = nullptr;   // optional toast when turned on
    const char* on_notice_en = nullptr;   // optional toast when turned on
    const char* off_notice_zh = nullptr;  // optional toast when turned off
    const char* off_notice_en = nullptr;  // optional toast when turned off
    bool experimental = true;             // true = gameplay-altering / experimental; false = read-only UX enhancement
    void (*draw_custom)(bool lang_zh) = nullptr;  // optional custom ImGui block rendered indented under the toggle while on
};

// One value of a GameChoice row.
struct GameChoiceOption {
    const char* value = nullptr;     // written to nxrt.ini
    const char* label_zh = nullptr;  // Chinese label (UTF-8)
    const char* label_en = nullptr;  // English label (UTF-8)
};

// A live multi-value nxrt.ini setting, drawn as a cycling row under its parent GameToggle while that toggle is on; without a parent, after
// the toggles.
struct GameChoice {
    const char* id = nullptr;          // unique ImGui widget id
    const char* section = nullptr;     // nxrt.ini section, shared with the parent toggle
    const char* key = nullptr;         // nxrt.ini key
    const char* parent_key = nullptr;  // the GameToggle key this row belongs to; null: a row of its own
    const char* label_zh = nullptr;
    const char* label_en = nullptr;
    const char* desc_zh = nullptr;
    const char* desc_en = nullptr;
    const GameChoiceOption* options = nullptr;  // options[0] is the default (used when the key is absent or unknown)
    unsigned option_count = 0;
};

// A live whole number of nxrt.ini, drawn as a slider: under its parent GameToggle while that is on, or on its own without a parent.
struct GameSlider {
    const char* id = nullptr;          // unique ImGui widget id
    const char* section = nullptr;     // nxrt.ini section
    const char* key = nullptr;         // nxrt.ini key; the port reads it with config_get_int
    const char* parent_key = nullptr;
    int min = 0, max = 100, step = 1;
    int default_val = 0;
    const char* format = nullptr;      // printf format of the value: "%d%%"
    const char* label_zh = nullptr;
    const char* label_en = nullptr;
    const char* desc_zh = nullptr;
    const char* desc_en = nullptr;
};

struct GameDefaults {
    const char* settings_text = "";                  // the factory settings file
    int defaults_rev = 0;                            // the [meta] defaults_rev this build writes; bump it together with a new addition
    const GameDefaultAddition* additions = nullptr;
    unsigned addition_count = 0;
    const GameVocabulary* vocabulary = nullptr;      // the names of the action and context slots (below)
    const struct GameDefaultChange* changes = nullptr;
    unsigned change_count = 0;
    const GameToggle* toggles = nullptr;             // title-registered live toggles for F1 Gameplay / Extras tab
    unsigned toggle_count = 0;
    const GameChoice* choices = nullptr;             // rows shown under their parent toggle while it is on
    unsigned choice_count = 0;
    const GameSlider* sliders = nullptr;
    unsigned slider_count = 0;
};

}  // namespace nxrt::play
