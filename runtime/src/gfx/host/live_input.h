// SPDX-License-Identifier: GPL-3.0-or-later
// The host's input source: keyboard, mouse and every pad, for a game whose main loop is not known to play mode (nxrt/host.h, HostInput::Live).
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

#include "nxrt/gfx.h"
#include "nxrt/input_source.h"
#include "nxrt/menu_pointer.h"

namespace nxrt::host {

// One stick axis from two opposite keys and whether the other axis is held too: a diagonal is as long as a straight push, not 1.41 times.
constexpr int key_axis(bool plus, bool minus, bool other_held) {
    const int v = other_held ? 23169 : 32767;       // 32767 / sqrt(2), rounded down
    return plus == minus ? 0 : plus ? v : -v;
}

// The hid service samples an InputSource every 5 ms from its own thread; this one reads the state itself. Scripted presses (input_script.h) stay on
// top of it, so a scripted run and a person can drive one process. NX_NO_INPUT=1 turns the live part off.
class LiveInput final : public hid::ManualInputSource {
public:
    void poll(hid::InputSnapshot& out) override;

    gfx::Renderer* renderer = nullptr;                            // for the F12 screenshot
    void (*menu_parts)(std::vector<input::Part>& out) = nullptr;  // what the game's menus draw, so the mouse can point at entries
    void (*menu_dump)() = nullptr;                                // writes them to the log
    bool mouse_touch = false;                                     // the mouse is a finger on the touch screen

private:
    void live(hid::InputSnapshot& out);
    void write_raw_frame();
    unsigned shots = 0;
    int f12_left = 0;                      // frames still to write from one F12 press (NXRT_SHOT_BURST)
    std::vector<uint8_t> shot_raw_buf;     // NXRT_SHOT_RAW: the last captured frame, RGBA
    uint32_t shot_raw_w = 0, shot_raw_h = 0;
    bool shot_raw_have = false;
    unsigned shot_raw_idx = 0;
    bool f12_was_down = false;
    bool f11_was_down = false;
};

}  // namespace nxrt::host
