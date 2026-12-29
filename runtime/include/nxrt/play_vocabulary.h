// SPDX-License-Identifier: GPL-3.0-or-later
// The context and action slots of play mode and the tables in which a game names them and gives its factory bindings (GameDefaults in
// nxrt/play_defaults.h points at them). What the slots mean: src/gfx/play/play_types.h.
#pragma once
#include <cstdint>

namespace nxrt::play {

// ---- contexts ----------------------------------------------------------------------------------------------------------------
// Play: the game in play. Alt: in play in the alternate body (a second control scheme). Inspect: in play with an inspect mode on.
enum class Ctx : uint8_t { All = 0, Play, Alt, Map, Menu, Inspect, kCount };
constexpr int kCtxCount = static_cast<int>(Ctx::kCount);

// ---- actions -----------------------------------------------------------------------------------------------------------------
enum class Act : uint8_t {
    None = 0,
    // left stick
    MoveForward, MoveBack, MoveLeft, MoveRight,
    // right stick (keyboard look; the mouse does not use these)
    LookUp, LookDown, LookLeft, LookRight,
    // game actions (mpr: fire, lock on, missile, jump, morph ball, free look, map, pause, confirm, back)
    Primary, Target, Secondary, Jump, AltForm, LookHold, Map, Pause, Confirm, Back,
    DpadUp, DpadDown, DpadLeft, DpadRight,
    SetA1, SetA2, SetA3, SetA4,            // select one of four in the cycled set (mpr: the beams power, wave, ice, plasma)
    SetB1, SetB2, SetB3, SetB4,            // select one of four in a second set (mpr: the visors combat, scan, thermal, x-ray)
    SetANext, SetAPrev,                    // cycle set A (the mouse wheel)
    // raw Switch buttons, for anything the table above does not cover
    BtnA, BtnB, BtnX, BtnY, BtnL, BtnR, BtnZL, BtnZR, BtnPlus, BtnMinus, BtnLStick, BtnRStick,
    // a game-side switch with no Switch output (pkp: the Joy-Con 2 mouse mode, toggled by each activation)
    MouseMode,
    kCount
};
constexpr int kActCount = static_cast<int>(Act::kCount);

struct ActInfo {
    Act act;
    const char* name;           // the name used in the settings file: "move_forward" "btn_zl"; the game's for its slots (mpr: "fire" "beam_1")
    const char* default_out;    // the default [switch] entry in output syntax (parse_output in play_types.h): "ZR", "X+UP", "LS_UP" ... "" = none
};

// ---- what a game gives -------------------------------------------------------------------------------------------------------
// A factory binding that a later revision of the defaults added: a controls.ini that has [bindings.*] sections and a defaults_rev below
// `rev` gets it (only where the input is still unbound in that context, so the user's own choice wins).
struct GameDefaultAddition {
    int rev;
    Ctx ctx;
    const char* input;
    Act act;
};
// A factory setting that a later revision changed: a controls.ini below `rev` that still has the old factory value `from` takes `to` once
// (a value the player picked themselves stays).
struct GameDefaultChange {
    int rev;
    const char* section;   // "aim"
    const char* key;       // "lock_mode"
    const char* from;
    const char* to;
};

// The game's words for the generic slots (Info::play_defaults->vocabulary). Every part is optional: a null table keeps the generic names.
struct GameActLabel {
    Act act;
    const char* label;          // the launcher's row label (UTF-8): "Fire", "Power beam"
    const char* group;          // the launcher's group (UTF-8): "Combat", "Beams"
};
struct GameVocabulary {
    const ActInfo* acts = nullptr;                   // kActCount rows in enum order: the file names and factory outputs of every action
    const char* const* ctx_names = nullptr;          // kCtxCount names in enum order
    const GameActLabel* labels = nullptr;            // the launcher's Keyboard rows, in display order
    unsigned label_count = 0;
    // settings-file keys and launcher labels of the alternate-body and cycle settings (nullptr: the generic key)
    const char* key_alt_yaw = nullptr;               // [mouse] (mpr: "morph_yaw"; generic "alt_yaw")
    const char* key_alt_pitch = nullptr;             // [mouse] (mpr: "morph_pitch"; generic "alt_pitch")
    const char* key_wheel_cycles = nullptr;          // [mouse] (mpr: "wheel_beams"; generic "wheel_cycles")
    const char* key_alt_orbit = nullptr;             // [pad]   (mpr: "ball_orbit"; generic "alt_orbit")
    const char* key_alt_camera = nullptr;            // [mouse] on/off (mpr: "ball_camera"; generic "alt_camera")
    const char* key_alt_sens = nullptr;              // [mouse] one sensitivity for both directions, Source scale (mpr: "ball_sensitivity"; generic "alt_sensitivity")
    const char* label_alt_camera = nullptr;          // launcher slider (mpr: "Morph ball camera")
    const char* label_wheel_cycles = nullptr;        // launcher check box (mpr: "Mouse wheel changes the beam")
    const char* label_alt_camera_on = nullptr;       // launcher check box (mpr: "Mouse and right stick turn the morph ball camera")
};

}  // namespace nxrt::play
