// SPDX-License-Identifier: GPL-3.0-or-later
// Play mode: from a gamepad as SDL reports it to the Switch pad the game expects. Pure functions, no SDL calls, no state.
#pragma once
#include "nxrt/input_source.h"
#include "nxrt/platform.h"
#include "play_types.h"

namespace nxrt::play {

// Fills out->buttons, out->left and out->right from the raw pad. Other fields of *out (connected, style, six_axis, colours) are untouched.
//  buttons   Switch button bits (hid::btn(hid::kBtnA) ...).
//            Each pressed physical source adds cfg.remap[source] when that is not kPadDefault (the bits of the value; 0 adds nothing, and the
//            built-in mapping of that source is then not added). A source with kPadDefault adds the built-in mapping below.
//            Face buttons: cfg.label_abxy = true maps by the printed label (raw.face_label: label A -> Switch A, B -> B, X -> X, Y -> Y), so an
//            Xbox pad's bottom button (label A) is Switch A; false maps by position: SOUTH -> B, EAST -> A, WEST -> Y, NORTH -> X.
//            LEFT_SHOULDER -> L, RIGHT_SHOULDER -> R, START -> PLUS, BACK -> MINUS, LEFT_STICK -> LStick click, RIGHT_STICK -> RStick click,
//            DPAD_* -> Up/Down/Left/Right. Triggers: axis value / 32767 >= cfg.trigger_threshold -> ZL / ZR. GUIDE and MISC1 do nothing.
//  sticks    raw axis / 32768 (clamped to -1..1), y flipped (SDL y down = +, hid y up = +), radial dead zone cfg.stick_deadzone with the
//            remaining travel rescaled to 0..1 ((len - dz) / (1 - dz)), then * 32767 rounded; the result is within +-32767.
// Stick dead zones: cfg.stick_deadzone for the left stick, cfg.right_deadzone for the right one.
// Outer zone (left stick only): cfg.stick_max (0.5..1, default 1 = off). The travel from the dead zone to stick_max is rescaled to 0..1, so a raw
// radius at or past stick_max gives full deflection.
// A device SDL has no gamepad mapping for reports its own button order only (the HID one: shoulders 4 and 5, Back 6, Start 7, sticks 8 and 9):
// its mask as SDL's gamepad mask. raw.buttons when there is one.
uint32_t gamepad_buttons(const platform::GamepadRaw& raw);

void map_pad(const platform::GamepadRaw& raw, const PadSettings& cfg, hid::NpadInput* out);

// The right stick as the game's look input, in play: vertical flipped when cfg.invert_y, both axes times cfg.look_sens (clamped to 0.25..3), then pulled back
// onto the unit circle. Menus and the map do not call this (their stick is not a look).
hid::StickValue adjust_look_stick(hid::StickValue right, const PadSettings& cfg);

// The Switch button bits the built-in mapping gives a physical source (the kPadDefault case of map_pad), for a pad with the printed labels
// A B X Y on SOUTH EAST WEST NORTH (label_abxy true: South A, East B, West X, North Y; false: South B, East A, West Y, North X).
// LEFT_TRIGGER -> ZL, RIGHT_TRIGGER -> ZR, the other sources as in map_pad. Returns 0 for kCount.
uint64_t pad_default_buttons(PadSrc src, bool label_abxy);

// Gyro and accelerometer in SDL axes (m/s^2, rad/s; x right, y up out of the pad's face, z to the player) to the six-axis sample the hid
// service stores (G, revolutions per second), as yuzu's SDL driver does it: accel = (-ax, az, -ay) / 9.80665, gyro = (gx, -gz, gy) / (2 pi)
// * cfg.gyro_scale. A pad lying still, face up (SDL accel (0, +9.80665, 0)) gives accel (0, 0, -1). at_rest = |gyro| < 0.01 rev/s on every axis.
// cfg.gyro = false gives the rest sample
// (accel (0, 0, -1), gyro 0, at_rest).
void map_sensors(const float accel_sdl[3], const float gyro_sdl[3], const PadSettings& cfg, hid::SixAxisSample* out);

// Rumble: the Switch gives an amplitude/frequency pair per hand (nn::hid::VibrationValue: low band and high band). Returns the two SDL
// motor strengths (0..65535): low = low band amplitude, high = high band amplitude, both clamped to 0..1, times cfg.rumble_scale, clamped
// again, times 65535 and rounded. cfg.rumble = false gives (0, 0).
void map_rumble(float amp_low, float amp_high, const PadSettings& cfg, uint16_t* low, uint16_t* high);

// An amplitude sent with the Switch 2 command, for an ordinary pad's motor. The console's controllers amplify what games send (half of it is
// near 0.012), and a motor does not even start at that. Curve measured by RenHDrum (src/nx2.rs, MIT): below 0.004 nothing, then through
// (0.004, 0.03), (0.1, 0.24), (0.5, 0.57) and (1, 0.975).
float switch2_amplitude(float amp);

// What the pads' motors do over time. A pulse is held for kHoldNs (a motor needs that long to be felt), and a game that has sent nothing for
// kSilenceNs is taken to have stopped: some end a rumble that way, without a last zero (RenHDrum's watchdog).
struct RumbleState {
    static constexpr uint64_t kHoldNs = 40'000'000, kSilenceNs = 250'000'000, kRefreshNs = 100'000'000;
    uint16_t low = 0, high = 0;                 // what the pads were last told
    // The amplitudes now and when the game last sent any. True: tell the pads low and high (they changed, or the last order runs out).
    bool step(float amp_low, float amp_high, uint64_t sent_ns, uint64_t now_ns, const PadSettings& cfg);

private:
    uint64_t hold_until_[2] = {}, told_ns_ = 0;
};

}  // namespace nxrt::play
