// SPDX-License-Identifier: GPL-3.0-or-later
// Play mode pad mapping: SDL gamepad state to the Switch pad state. Pure functions, see pad_map.h for the rules.
#include "play/pad_map.h"

#include <algorithm>
#include <cmath>

namespace nxrt::play {
namespace {

// SDL_GamepadButton bit numbers (platform.h GamepadRaw::buttons).
enum SdlButton : int {
    kSdlSouth = 0, kSdlEast, kSdlWest, kSdlNorth, kSdlBack, kSdlGuide, kSdlStart, kSdlLeftStick, kSdlRightStick,
    kSdlLeftShoulder, kSdlRightShoulder, kSdlDpadUp, kSdlDpadDown, kSdlDpadLeft, kSdlDpadRight, kSdlMisc1,
};
// SDL_GamepadAxis order (platform.h GamepadRaw::axes).
enum SdlAxis : int { kAxisLeftX = 0, kAxisLeftY, kAxisRightX, kAxisRightY, kAxisLeftTrigger, kAxisRightTrigger };

// Face buttons, indexed by the physical position (SOUTH, EAST, WEST, NORTH).
// By printed label: label 0 (A), 1 (B), 2 (X), 3 (Y) is the Switch button of the same name.
constexpr hid::NpadButtonBit kLabelBtn[4] = {hid::kBtnA, hid::kBtnB, hid::kBtnX, hid::kBtnY};
// By position: the bottom button is Switch B, right is A, left is Y, top is X.
constexpr hid::NpadButtonBit kPosBtn[4] = {hid::kBtnB, hid::kBtnA, hid::kBtnY, hid::kBtnX};

struct ButtonMap {
    int sdl;
    PadSrc src;
    hid::NpadButtonBit btn;
};
constexpr ButtonMap kOtherButtons[] = {
    {kSdlLeftShoulder, PadSrc::LeftShoulder, hid::kBtnL},   {kSdlRightShoulder, PadSrc::RightShoulder, hid::kBtnR},
    {kSdlStart, PadSrc::Start, hid::kBtnPlus},              {kSdlBack, PadSrc::Back, hid::kBtnMinus},
    {kSdlLeftStick, PadSrc::LeftStick, hid::kBtnStickL},    {kSdlRightStick, PadSrc::RightStick, hid::kBtnStickR},
    {kSdlDpadUp, PadSrc::DpadUp, hid::kBtnUp},              {kSdlDpadDown, PadSrc::DpadDown, hid::kBtnDown},
    {kSdlDpadLeft, PadSrc::DpadLeft, hid::kBtnLeft},        {kSdlDpadRight, PadSrc::DpadRight, hid::kBtnRight},
};

// SDL stick axis (-32768..32767) to -1..1.
double norm_axis(int16_t v) { return std::clamp(v / 32768.0, -1.0, 1.0); }

// -1..1 to the hid range, rounded and clamped.
int32_t to_stick(double v) {
    const long r = std::lround(v * 32767.0);
    return static_cast<int32_t>(std::clamp(r, -32767L, 32767L));
}

// Radial dead zone and outer zone. x, y are -1..1 (hid y up = +). dz is already clamped to 0..0.9, max_zone to 0.5..1.
// The travel between dz and max_zone is rescaled to 0..1 and anything past max_zone is full deflection, so a stick that only reaches 0.96 of its
// range can still give the game a full push. max_zone 1 is the plain dead zone rescale.
hid::StickValue stick(double x, double y, double dz, double max_zone) {
    const double len = std::sqrt(x * x + y * y);
    if (len > 1.0) {  // square corners: pull back onto the unit circle so the result never exceeds full deflection
        x /= len;
        y /= len;
    }
    const double r = std::min(len, 1.0);
    if (r <= dz) return {};
    const double hi = std::min(1.0, std::max(max_zone, dz + 0.05));   // always past the dead zone
    const double s = std::min(1.0, (r - dz) / (hi - dz)) / r;
    return {to_stick(x * s), to_stick(y * s)};
}

// Rumble amplitude 0..1 times the scale, clamped, to a motor value 0..65535.
uint16_t motor(float amp, double scale) {
    double v = std::clamp(static_cast<double>(amp), 0.0, 1.0) * scale;
    if (!(v > 0.0)) return 0;
    v = std::min(v, 1.0);
    return static_cast<uint16_t>(std::lround(v * 65535.0));
}

}  // namespace

uint32_t gamepad_buttons(const platform::GamepadRaw& raw) {
    if (raw.buttons || !raw.raw_buttons) return raw.buttons;
    static constexpr int8_t kSdl[15] = {0, 1, 2, 3, kSdlLeftShoulder, kSdlRightShoulder, kSdlBack, kSdlStart, kSdlLeftStick, kSdlRightStick, -1,
                                        kSdlDpadUp, kSdlDpadDown, kSdlDpadLeft, kSdlDpadRight};
    uint32_t m = 0;
    for (int i = 0; i < 15; ++i)
        if (kSdl[i] >= 0 && ((raw.raw_buttons >> i) & 1u)) m |= 1u << kSdl[i];
    return m;
}

void map_pad(const platform::GamepadRaw& raw, const PadSettings& cfg, hid::NpadInput* out) {
    uint64_t bits = 0;
    // A pressed source adds its remap, or its built-in buttons when it has none (kPadDefault).
    auto press = [&](PadSrc src, uint64_t builtin) {
        const uint64_t remap = cfg.remap[static_cast<int>(src)];
        bits |= remap == kPadDefault ? builtin : remap;
    };

    for (int pos = 0; pos < 4; ++pos) {
        if (!(raw.buttons & (1u << pos))) continue;
        const uint8_t label = raw.face_label[pos];
        // An out-of-range label has no meaning; fall back to the position.
        const bool by_label = cfg.label_abxy && label < 4;
        press(static_cast<PadSrc>(pos), hid::btn(by_label ? kLabelBtn[label] : kPosBtn[pos]));
    }
    for (const ButtonMap& m : kOtherButtons) {
        if (raw.buttons & (1u << m.sdl)) press(m.src, hid::btn(m.btn));
    }

    if (raw.axes[kAxisLeftTrigger] / 32767.0 >= cfg.trigger_threshold) press(PadSrc::LeftTrigger, hid::btn(hid::kBtnZL));
    if (raw.axes[kAxisRightTrigger] / 32767.0 >= cfg.trigger_threshold) press(PadSrc::RightTrigger, hid::btn(hid::kBtnZR));

    const double dz = std::clamp(cfg.stick_deadzone, 0.0, 0.9), rdz = std::clamp(cfg.right_deadzone, 0.0, 0.9);
    out->buttons = bits;
    const double lmax = std::clamp(cfg.stick_max, 0.5, 1.0);
    out->left = stick(norm_axis(raw.axes[kAxisLeftX]), -norm_axis(raw.axes[kAxisLeftY]), dz, lmax);
    out->right = stick(norm_axis(raw.axes[kAxisRightX]), -norm_axis(raw.axes[kAxisRightY]), rdz, 1.0);
}

hid::StickValue adjust_look_stick(hid::StickValue right, const PadSettings& cfg) {
    const double k = std::clamp(cfg.look_sens, 0.25, 3.0);
    double x = right.x / 32767.0 * k, y = right.y / 32767.0 * k * (cfg.invert_y ? -1.0 : 1.0);
    const double len = std::sqrt(x * x + y * y);
    if (len > 1.0) {
        x /= len;
        y /= len;
    }
    return {to_stick(x), to_stick(y)};
}

uint64_t pad_default_buttons(PadSrc src, bool label_abxy) {
    switch (src) {
        case PadSrc::South:
        case PadSrc::East:
        case PadSrc::West:
        case PadSrc::North: {
            const int pos = static_cast<int>(src);
            return hid::btn(label_abxy ? kLabelBtn[pos] : kPosBtn[pos]);
        }
        case PadSrc::LeftTrigger: return hid::btn(hid::kBtnZL);
        case PadSrc::RightTrigger: return hid::btn(hid::kBtnZR);
        default: break;
    }
    for (const ButtonMap& m : kOtherButtons) {
        if (m.src == src) return hid::btn(m.btn);
    }
    return 0;
}

void map_sensors(const float accel_sdl[3], const float gyro_sdl[3], const PadSettings& cfg, hid::SixAxisSample* out) {
    constexpr double kGravity = 9.80665;
    constexpr double kTwoPi = 6.283185307179586;
    // SDL: x to the right, y up out of a pad that lies flat, z towards the player; a pad at rest reports +9.8 on y. The console's: a pad at rest
    // reports (0, 0, -1), y points away from the player. The same table as yuzu's SDL driver.
    constexpr int kFrom[3] = {0, 2, 1};
    constexpr double kAccel[3] = {-1.0, 1.0, -1.0}, kGyro[3] = {1.0, -1.0, 1.0};

    if (!cfg.gyro) {
        *out = hid::SixAxisSample{};   // the rest sample: accel (0, 0, -1), gyro 0, at_rest
        return;
    }
    for (int i = 0; i < 3; ++i) {
        out->accel[i] = static_cast<float>(kAccel[i] * accel_sdl[kFrom[i]] / kGravity);
    }
    bool at_rest = true;
    for (int i = 0; i < 3; ++i) {
        out->gyro[i] = static_cast<float>(kGyro[i] * gyro_sdl[kFrom[i]] / kTwoPi * cfg.gyro_scale);
        if (std::fabs(out->gyro[i]) >= 0.01f) at_rest = false;
    }
    out->at_rest = at_rest;
}

void map_rumble(float amp_low, float amp_high, const PadSettings& cfg, uint16_t* low, uint16_t* high) {
    if (!cfg.rumble) {
        *low = 0;
        *high = 0;
        return;
    }
    *low = motor(amp_low, cfg.rumble_scale);
    *high = motor(amp_high, cfg.rumble_scale);
}

float switch2_amplitude(float amp) {
    if (!(amp > 0.004f)) return 0.0f;           // NaN too
    if (amp >= 1.0f) return 0.975f;
    if (amp < 0.1f) return 0.03f + (amp - 0.004f) * (0.24f - 0.03f) / (0.1f - 0.004f);
    if (amp < 0.5f) return 0.24f + (amp - 0.1f) * (0.57f - 0.24f) / 0.4f;
    return 0.57f + (amp - 0.5f) * (0.975f - 0.57f) / 0.5f;
}

bool RumbleState::step(float amp_low, float amp_high, uint64_t sent_ns, uint64_t now_ns, const PadSettings& cfg) {
    const bool silent = now_ns > sent_ns && now_ns - sent_ns > kSilenceNs;
    uint16_t want[2];
    map_rumble(silent ? 0.0f : amp_low, silent ? 0.0f : amp_high, cfg, &want[0], &want[1]);
    uint16_t* const have[2] = {&low, &high};
    bool tell = false;
    for (int i = 0; i < 2; ++i) {
        if (want[i] > *have[i]) hold_until_[i] = now_ns + kHoldNs;
        else if (now_ns < hold_until_[i] && cfg.rumble) continue;     // a stronger pulse has not been felt yet
        tell |= want[i] != *have[i];
        *have[i] = want[i];
    }
    tell |= (low || high) && now_ns - told_ns_ > kRefreshNs;
    if (tell) told_ns_ = now_ns;
    return tell;
}

}  // namespace nxrt::play
