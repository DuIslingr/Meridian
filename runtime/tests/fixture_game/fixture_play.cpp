// SPDX-License-Identifier: GPL-3.0-or-later
// The fixture game's controls: a shooter with every feature the settings file has (alternate body, a weapon wheel, contexts, factory values that
// a later revision changed). The names and the layout come from nxrecomp's first game (drakolordx7, GPL-3.0-or-later), whose tests these were.
#include "play/play_game.h"
#include "play/play_types.h"

namespace {
using namespace nxrt::play;

const ActInfo kActs[] = {
    {Act::None, "none", ""},
    {Act::MoveForward, "move_forward", "LS_UP"},
    {Act::MoveBack, "move_back", "LS_DOWN"},
    {Act::MoveLeft, "move_left", "LS_LEFT"},
    {Act::MoveRight, "move_right", "LS_RIGHT"},
    {Act::LookUp, "look_up", "RS_UP"},
    {Act::LookDown, "look_down", "RS_DOWN"},
    {Act::LookLeft, "look_left", "RS_LEFT"},
    {Act::LookRight, "look_right", "RS_RIGHT"},
    {Act::Primary, "fire", "ZR"},
    {Act::Target, "lock_on", "ZL"},
    {Act::Secondary, "missile", "R"},
    {Act::Jump, "jump", "B"},
    {Act::AltForm, "morph", "Y"},
    {Act::LookHold, "free_look", "RSTICK"},
    {Act::Map, "map", "PLUS"},
    {Act::Pause, "pause", "MINUS"},
    {Act::Confirm, "confirm", "A"},
    {Act::Back, "back", "B"},
    {Act::DpadUp, "dpad_up", "UP"},
    {Act::DpadDown, "dpad_down", "DOWN"},
    {Act::DpadLeft, "dpad_left", "LEFT"},
    {Act::DpadRight, "dpad_right", "RIGHT"},
    {Act::SetA1, "beam_1", "X+UP"},
    {Act::SetA2, "beam_2", "X+RIGHT"},
    {Act::SetA3, "beam_3", "X+DOWN"},
    {Act::SetA4, "beam_4", "X+LEFT"},
    {Act::SetB1, "visor_1", "UP"},
    {Act::SetB2, "visor_2", "RIGHT"},
    {Act::SetB3, "visor_3", "DOWN"},
    {Act::SetB4, "visor_4", "LEFT"},
    {Act::SetANext, "beam_next", ""},
    {Act::SetAPrev, "beam_prev", ""},
    {Act::BtnA, "btn_a", "A"},
    {Act::BtnB, "btn_b", "B"},
    {Act::BtnX, "btn_x", "X"},
    {Act::BtnY, "btn_y", "Y"},
    {Act::BtnL, "btn_l", "L"},
    {Act::BtnR, "btn_r", "R"},
    {Act::BtnZL, "btn_zl", "ZL"},
    {Act::BtnZR, "btn_zr", "ZR"},
    {Act::BtnPlus, "btn_plus", "PLUS"},
    {Act::BtnMinus, "btn_minus", "MINUS"},
    {Act::BtnLStick, "btn_lstick", "LSTICK"},
    {Act::BtnRStick, "btn_rstick", "RSTICK"},
    {Act::MouseMode, "mouse_mode", ""},
};
static_assert(sizeof kActs / sizeof kActs[0] == kActCount, "one row per Act");

const char* const kCtxNames[] = {"all", "gameplay", "morph", "map", "menu", "scan"};
static_assert(sizeof kCtxNames / sizeof kCtxNames[0] == kCtxCount, "one name per Ctx");

const GameVocabulary kVocabulary = [] {
    GameVocabulary v;
    v.acts = kActs;
    v.ctx_names = kCtxNames;
    v.key_alt_yaw = "morph_yaw";
    v.key_alt_pitch = "morph_pitch";
    v.key_wheel_cycles = "wheel_beams";
    v.key_alt_orbit = "ball_orbit";
    v.key_alt_camera = "ball_camera";
    v.key_alt_sens = "ball_sensitivity";
    return v;
}();

const GameDefaultAddition kAdditions[] = {{2, Ctx::Map, "X", Act::BtnX}};
const GameDefaultChange kChanges[] = {{3, "aim", "lock_mode", "classic", "free"}};

const char* const kSettings = R"INI([meta]
defaults_rev = 3

[mouse]
yaw = 0.000767945
pitch = 0.000767945
ball_camera = 1
ball_sensitivity = 2
invert_y = 0
invert_x = 0
menu_cursor = 1
wheel_beams = 1

[aim]
lock_mode = free
free_lock_margin = 0.15

[camera]
gun_drives_view = 1

[tweaks]
skip_intro = 0
skip_boot_logos = 0
fast_menus = 0
menu_speed = 2

[pad]
label_abxy = 0
deadzone = 0.10
trigger_threshold = 0.35
gyro = 1
gyro_scale = 1.0
rumble = 1
rumble_scale = 1.0
ball_orbit = 2.0

[timing]
tap_ms = 200
hold_ms = 250
double_ms = 300
pulse_ms = 80

[display]
window_mode = windowed
vsync = 1
fps_cap = 60
width = 1280
height = 720
keep_aspect = 1
# Internal render size as a percent of the window size, 25..400; applies at the next start. Ignored while a fixed size is set.
render_scale = 100
# Fixed internal width, 0 = follow the window, otherwise 320..16384; applies at the next start.
render_width = 0
# Fixed internal height, 0 = follow the window, otherwise 320..16384; applies at the next start.
render_height = 0
# Forced aspect ratio of the 3D view and HUD: 0 = auto, otherwise 1.0..5.0 (16:9 is 1.7778); applies at the next start.
aspect = 0
fov_offset = 0
dynamic_resolution = 0
anisotropy = 0
lod_bias = 0
bloom = 1
chromatic_aberration = 1
# Faster GPU memory: copies of the game's vertex and index data in video memory (up to 2 GiB of it); applies at the next start.
fast_gpu_memory = 1
# Fewer GPU pipeline waits between render passes; applies at the next start.
fewer_gpu_waits = 1

[prompts]
style = auto

[fps]
show = 0
key = F10
corner = top_left
detail = 1
in_screenshots = 0

[padmap]
south = default
east = default
west = default
north = default
left_shoulder = default
right_shoulder = default
left_trigger = default
right_trigger = default
start = default
back = default
left_stick = default
right_stick = default
dpad_up = default
dpad_down = default
dpad_left = default
dpad_right = default

[bindings.all]
W = move_forward
S = move_back
A = move_left
D = move_right
Up = dpad_up
Down = dpad_down
Left = dpad_left
Right = dpad_right
Mouse1 = fire
Mouse2 = missile
Mouse3 = lock_on
F = missile
Q = lock_on
Space = jump
Left Ctrl = morph
C = morph
Left Alt = free_look
Tab = map
M = map
Escape = pause
1 = beam_1
2 = beam_2
3 = beam_3
4 = beam_4
5 = visor_1
6 = visor_2
7 = visor_3
8 = visor_4
WheelUp = beam_prev
WheelDown = beam_next

[bindings.gameplay]

[bindings.morph]

[bindings.scan]

[bindings.menu]
Return = confirm
Keypad Enter = confirm
Space = confirm
Mouse1 = confirm
Escape = back
Backspace = back
Mouse3 = back
Q = btn_l
E = btn_r
PageUp = btn_l
PageDown = btn_r
WheelUp = dpad_up
WheelDown = dpad_down
Left Ctrl = none
C = none
F = none
Left Alt = none
1 = none
2 = none
3 = none
4 = none
5 = none
6 = none
7 = none
8 = none
Mouse2 = none

[bindings.map]
X = btn_x
Return = confirm
Keypad Enter = confirm
Space = confirm
Mouse1 = confirm
Escape = back
Backspace = back
Mouse3 = back
Q = btn_l
E = btn_r
PageUp = btn_l
PageDown = btn_r
WheelUp = look_up
WheelDown = look_down
Left Ctrl = none
C = none
F = none
Left Alt = none
1 = none
2 = none
3 = none
4 = none
5 = none
6 = none
7 = none
8 = none
Mouse2 = none
)INI";
}  // namespace

const nxrt::play::GameDefaults& fixture_play_defaults() {
    static const GameDefaults d = [] {
        GameDefaults g;
        g.settings_text = kSettings;
        g.defaults_rev = 3;
        g.additions = kAdditions;
        g.addition_count = 1;
        g.vocabulary = &kVocabulary;
        g.changes = kChanges;
        g.change_count = 1;
        return g;
    }();
    return d;
}

const nxrt::play::GamePlay& fixture_play() {
    static const GamePlay p = [] {
        GamePlay g;
        g.frame_update = 0x1000;   // no code there: a test calls the hook itself
        return g;
    }();
    return p;
}
