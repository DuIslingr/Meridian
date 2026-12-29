// SPDX-License-Identifier: GPL-3.0-or-later
// Keyboard, mouse and pads into the hid service (live_input.h). Taken out of the Xenoblade ports' start-up files (weile10000, leitoga and others:
// CREDITS.md), where each game carried its own copy.
//   keyboard  GetAsyncKeyState (thread safe; off Windows src/core/win_compat answers it from SDL's keyboard state), only with the focus
//   pads      platform::gamepad_poll, SDL's cached state: play mode pumps SDL on the window's thread
#ifdef _WIN32
#include <windows.h>
#else
#include "nxrt/win_compat.h"
#endif

#include "live_input.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "host_internal.h"
#include "input_script.h"
#include "nxrt/fast_start.h"
#include "nxrt/input.h"
#include "nxrt/log.h"
#include "nxrt/mouse_menu.h"
#include "nxrt/nvn.h"
#include "nxrt/nvn_backend.h"
#include "nxrt/platform.h"
#include "nxrt/play.h"
#include "nxrt/stick.h"

namespace nxrt::host {
namespace {
bool down(int vk) { return (::GetAsyncKeyState(vk) & 0x8000) != 0; }
// A hotkey is polled now and then, so a quick tap can fall between two polls. The low bit is set when the key went down since the previous call and
// is cleared by it, which catches that tap. Both bits from one call: a second call would find the low one cleared by the first.
bool hit(int vk) { return (::GetAsyncKeyState(vk) & 0x8001) != 0; }
}  // namespace

void LiveInput::poll(hid::InputSnapshot& out) {
    hid::ManualInputSource::poll(out);   // scripted presses / connected pads from the harness
    live(out);
    route_record(out);                   // what the game saw, for NX_ROUTE_OUT
}

// Half resolution, raw RGBA, header of two uint32 (w, h): a burst that comes out in order and consecutive.
void LiveInput::write_raw_frame() {
    if (shot_raw_w < 2 || shot_raw_h < 2) return;
    // The capture fills the vector and the dimensions together; anything else means a frame was skipped and the two no
    // longer describe each other. Reading it without this check faulted at once (2026-11-21).
    const size_t want = static_cast<size_t>(shot_raw_w) * shot_raw_h * 4;
    if (shot_raw_buf.size() != want) {
        static bool said = false;
        if (!said) {
            said = true;
            NXLOG_E("input", "raw burst: buffer %zu bytes, but %ux%u needs %zu: skipped", shot_raw_buf.size(), shot_raw_w, shot_raw_h, want);
        }
        return;
    }
    const uint32_t w = shot_raw_w / 2, h = shot_raw_h / 2;
    std::vector<uint8_t> half(static_cast<size_t>(w) * h * 4);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* r0 = shot_raw_buf.data() + static_cast<size_t>(2 * y) * shot_raw_w * 4;
        const uint8_t* r1 = r0 + static_cast<size_t>(shot_raw_w) * 4;
        uint8_t* o = half.data() + static_cast<size_t>(y) * w * 4;
        for (uint32_t x = 0; x < w; ++x)
            for (int c = 0; c < 4; ++c)
                o[x * 4 + c] = static_cast<uint8_t>((r0[static_cast<size_t>(2 * x) * 4 + c] + r0[static_cast<size_t>(2 * x + 1) * 4 + c] +
                                                     r1[static_cast<size_t>(2 * x) * 4 + c] + r1[static_cast<size_t>(2 * x + 1) * 4 + c]) / 4);
    }
    CreateDirectoryA("shots_raw", nullptr);
    char path[64];
    std::snprintf(path, sizeof path, "shots_raw/frame_%04u.bin", shot_raw_idx++);
    if (FILE* f = std::fopen(path, "wb")) {
        const uint32_t head[2] = {w, h};
        std::fwrite(head, sizeof head, 1, f);
        std::fwrite(half.data(), 1, half.size(), f);
        std::fclose(f);
    }
}

void LiveInput::live(nxrt::hid::InputSnapshot &out) {
    using namespace nxrt::hid;
    static const bool off = host::env("NO_INPUT") != nullptr;
    if (off) return;
    int kx = 0, ky = 0, klx = 0, kly = 0;       // keyboard sticks (full deflection)
    uint64_t kb = 0;
    // Keys belong to the window that has the focus. SDL's own focus flag never changes here (nothing pumps its event
    // queue), so ask Win32 for the foreground window: the same answer without needing an event pump.
#ifdef _WIN32
    const HWND own = static_cast<HWND>(nxrt::platform::native_hwnd());
    const HWND fg = ::GetForegroundWindow();
    const bool focused = own && fg == own;
#else
    // No HWND here: the test above never held, and every key and click was dropped. The window's thread pumps SDL (play.cpp), so its flag is live.
    void* const own = nxrt::platform::native_window();
    const bool focused = own && nxrt::platform::focused();
    void* const fg = focused ? own : nullptr;
#endif
    const bool menu_blocked = nxrt::play::overlay_blocks_game();
    // one line the first time a mapped key is down, so a hands-on session can be told from "the keyboard is not seen"
    static bool said_focus = false;
    if (!said_focus && own && (down('W') || down(VK_SPACE) || down(VK_RETURN) || down(VK_ESCAPE) || down('A'))) {
        said_focus = true;
        NXLOG_I("input", "keyboard seen: window %p, foreground %p (%s)", static_cast<void *>(own), static_cast<void *>(fg),
                focused ? "keys go to the game" : "the game does not have the focus: keys are ignored");
    }
    if (focused && !menu_blocked) {
        // left stick: WASD or the arrow keys; right stick (camera): IJKL
        const bool up = down('W') || down(VK_UP), dn = down('S') || down(VK_DOWN), rt = down('D') || down(VK_RIGHT), lt = down('A') || down(VK_LEFT);
        kx = key_axis(rt, lt, up != dn);
        ky = key_axis(up, dn, rt != lt);
        const bool cu = down('I'), cd = down('K'), cr = down('L'), cl = down('J');
        klx = key_axis(cr, cl, cu != cd);
        kly = key_axis(cu, cd, cr != cl);
        // face buttons and shoulders: Space/Enter = A, Backspace/Esc = B, U = X, O = Y, Q/E = L/R, 1/2 = ZL/ZR
        if (down(VK_SPACE) || (down(VK_RETURN) && !down(VK_MENU))) kb |= btn(kBtnA);   // Alt+Enter is the full screen key
        if (down(VK_BACK)) kb |= btn(kBtnB);   // Escape is left to the settings menu ([gfx] overlay_key)
        if (down('U')) kb |= btn(kBtnX);
        if (down('O')) kb |= btn(kBtnY);
        if (down('Q')) kb |= btn(kBtnL);
        if (down('E')) kb |= btn(kBtnR);
        if (down('1')) kb |= btn(kBtnZL);
        if (down('2')) kb |= btn(kBtnZR);
        if (down(VK_TAB) || down(VK_OEM_PLUS)) kb |= btn(kBtnPlus);
        if (down(VK_OEM_MINUS)) kb |= btn(kBtnMinus);
        if (down(VK_SHIFT)) kb |= btn(kBtnStickL);
        if (down(VK_CONTROL)) kb |= btn(kBtnStickR);
    }
    // The mouse: pointing at an entry of a menu selects it and a left click confirms that entry; where the game has no entries on screen a
    // left click is A. Right click = B, the wheel = one step up or down. (The buttons are read here, the pointer below, after the pads.)
    unsigned mouse_held = 0;
    bool wheel_step = false;
    {
        static nxrt::input::ClickGate clicks;
        static nxrt::input::WheelSteps wheel;
        const bool ours = focused && !menu_blocked;
        const uint64_t ms = ::GetTickCount64();
        const unsigned held = clicks.poll(ours, (down(VK_LBUTTON) ? 1u : 0u) | (down(VK_RBUTTON) ? 2u : 0u), ms);
        mouse_held = held;
        const float notches = nxrt::play::take_external_wheel();
        if (ours) wheel.add(notches);
        else wheel.clear();
        if (const int step = wheel.poll(ms)) { ky = 32767 * step; wheel_step = true; }
    }
    if (focused) {
        // F12: write the next presented frame as shots_manual/shot_NNNN.png (RGBA8). Works any time, also mid-cutscene.
        // NXRT_SHOT_BURST=N makes one press take the next N frames: a flicker that lasts a few frames cannot be caught by
        // hand, and a run of consecutive PNGs shows whether a part vanishes, moves or tears.
        static const int shot_burst = [] {
            const char* s = std::getenv("NXRT_SHOT_BURST");
            const int n = s ? std::atoi(s) : 1;
            return n > 0 ? n : 1;
        }();
        // NXRT_SHOT_RAW=1: the burst writes half-resolution raw RGBA instead of PNG. A 1440p PNG takes 200-300 ms to encode
        // and the capture is one slot, so at 60 fps only every tenth frame of a burst survives; raw frames come out in order
        // and consecutive, which is what a flicker that alternates per frame needs.
        static const bool shot_raw = std::getenv("NXRT_SHOT_RAW") != nullptr;
        const bool f12 = hit(VK_F12);
        if (f12 && !f12_was_down) {
            f12_left = shot_burst;
            shot_raw_have = false;
            shot_raw_idx = 0;
            NXLOG_I("input", "F12: %d frame(s) into %s", shot_burst, shot_raw ? "shots_raw" : "shots_manual");
        }
        f12_was_down = f12;
        if (shot_raw) {
            if (f12_left > 0 && shot_raw_have) {
                write_raw_frame();     // the buffer filled at the end of the previous frame
                --f12_left;
            }
            if (f12_left > 0 && renderer) {
                renderer->capture_next_frame(&shot_raw_buf, &shot_raw_w, &shot_raw_h);
                shot_raw_have = true;
                if (f12_left == 1) NXLOG_I("input", "F12: %d raw frame(s) written", shot_raw_idx);
            }
        } else if (f12_left > 0 && renderer) {
            char path[64];
            std::snprintf(path, sizeof path, "shots_manual/shot_%04u.png", ++shots);
            CreateDirectoryA("shots_manual", nullptr);
            renderer->request_screenshot(path);
            if (--f12_left == 0) NXLOG_I("input", "F12: %u screenshots written", shots);
        }
        // F9 or Ctrl+F11: trace the next presented frame (plain F11 is fullscreen toggle in play mode).
        const bool trace_key = hit(VK_F9) || (down(VK_CONTROL) && hit(VK_F11));
        if (trace_key && !f11_was_down) {
            static const int trace_span = [] {
                const char* s = std::getenv("NXRT_TRACE_SPAN");
                return s ? std::atoi(s) : 0;
            }();
            if (trace_span > 0) {
                nxrt::nvn::backend_trace_frames(trace_span);
                NXLOG_I("input", "F9/Ctrl+F11: tracing the next %d frames", trace_span);
            } else {
                nxrt::nvn::backend_trace_next_frame();
                NXLOG_I("input", "F9/Ctrl+F11: tracing the next frame (render targets -> trace_t<id>_<fmt>.png here)");
            }
        }
        f11_was_down = trace_key;
    } else if (down(VK_F12) || down(VK_F9)) {
        // a hotkey is held but the window does not have the focus: say so once, so a session log can tell it apart from
        // "the hotkey is broken"
        static bool said = false;
        if (!said) {
            said = true;
            NXLOG_I("input", "hotkey seen, but the game window is not the foreground window: click the window first");
        }
    }
    // mouse -> touch: the 3.0.0 guest ignores the pad's button bits, so the menu can still be driven by clicking
    // it. Left button down = one finger at the pointer, scaled from the window's client area to the 1280x720 touch screen.
    // Only for a game with touch controls (host::Game::mouse_touch) or with NX_TOUCH=1: elsewhere a click is the A button (above).
    static const bool touch_off = !mouse_touch && host::env("TOUCH") == nullptr;
    if (!touch_off && focused && own && !menu_blocked) {
        POINT pt{};
        RECT rc{};
        if (::GetCursorPos(&pt) && ::ScreenToClient(static_cast<HWND>(own), &pt) && ::GetClientRect(static_cast<HWND>(own), &rc)) {
            const int cw = rc.right - rc.left, ch = rc.bottom - rc.top;
            const bool lmb = (::GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
            if (lmb && cw > 0 && ch > 0) {
                int tx = static_cast<int>(static_cast<long long>(pt.x) * 1280 / cw);
                int ty = static_cast<int>(static_cast<long long>(pt.y) * 720 / ch);
                tx = std::clamp(tx, 0, 1279);
                ty = std::clamp(ty, 0, 719);
                out.touch.count = 1;
                out.touch.fingers[0].id = 0;
                out.touch.fingers[0].x = static_cast<uint32_t>(tx);
                out.touch.fingers[0].y = static_cast<uint32_t>(ty);
                static bool said = false;
                if (!said) {
                    said = true;
                    NXLOG_I("input", "touch: mouse -> touch at %d,%d (client %dx%d)", tx, ty, cw, ch);
                }
            }
        }
    }
    // gamepad: play mode pumps SDL's event queue on the window-owning main thread (play.cpp keyboard_service),
    // which keeps pad discovery and state fresh without cross-thread SDL_PollEvent races.
    const nxrt::play::LivePadConfig pcfg = nxrt::play::live_pad_config();
    int px = 0, py = 0, prx = 0, pry = 0;
    uint64_t pb = 0;
    uint32_t raw_buttons = 0;   // the SDL button mask as the pads report it (NX_PAD_DEBUG)
    uint32_t raw_unmapped = 0;  // the device's own mask, before SDL's gamepad mapping
    if (nxrt::input::gamepad_count()) {
        // SDL hands a pad that went away and came back a NEW instance id (a power-save drop, a Bluetooth hiccup, the
        // window losing the foreground and getting it again: the log shows "gamepad 3 added ... removed ... gamepad 4
        // added ..."). A cached id nothing answers to means no pad input for the rest of the run, which reads as "the
        // controller stopped working although it is fine", so keep the cached id only while the list still has it.
        nxrt::input::GamepadInfo list[8];
        const size_t n = nxrt::input::gamepad_list(list, 8);
        // Poll EVERY pad and merge the results; never let the first entry of the list veto the rest. Virtual Desktop
        // (and similar software) installs an "XBOX Synthetic Gamepad" that enumerates BEFORE the real pad and answers
        // every poll with zeros - taking list[0] then reads as "the controller is dead" while it is perfectly fine
        //. Merging also survives SDL handing a re-attached pad a new instance id.
        for (size_t i = 0; i < n; ++i) {
            nxrt::platform::GamepadRaw raw;
            if (!nxrt::platform::gamepad_poll(list[i].id, &raw)) continue;
            // SDL's gamepad mapping can report axes but no buttons at all (a synthetic pad, or a device it has no mapping for):
            // then the unmapped mask is the only thing left, so fall back to it. The bit positions differ:
            // SDL's gamepad order has BACK 4 / START 6 / LB 9 / RB 10 / L3 7 / R3 8, a device's own order is the HID one
            // (LB 4 / RB 5 / BACK 6 / START 7 / L3 8 / R3 9), so the fallback maps by that.
            const uint32_t m = raw.buttons;
            const bool raw_mode = (m == 0 && raw.raw_buttons != 0);
            raw_buttons |= raw_mode ? raw.raw_buttons : m;
            raw_unmapped |= raw.raw_buttons;
            auto has = [&](int bit) { return (m >> bit) & 1u; };
            auto hasr = [&](int bit) { return (raw.raw_buttons >> bit) & 1u; };
            auto map_face = [&](bool south, bool east, bool west, bool north) {
                if (pcfg.label_abxy) {
                    if (south) pb |= btn(kBtnA);
                    if (east)  pb |= btn(kBtnB);
                    if (west)  pb |= btn(kBtnX);
                    if (north) pb |= btn(kBtnY);
                } else {
                    if (east)  pb |= btn(kBtnA);
                    if (south) pb |= btn(kBtnB);
                    if (north) pb |= btn(kBtnX);
                    if (west)  pb |= btn(kBtnY);
                }
            };
            if (raw_mode) {
                map_face(hasr(0), hasr(1), hasr(2), hasr(3));
                if (hasr(4)) pb |= btn(kBtnL);
                if (hasr(5)) pb |= btn(kBtnR);
                if (hasr(6)) pb |= btn(kBtnMinus);
                if (hasr(7)) pb |= btn(kBtnPlus);
                if (hasr(8)) pb |= btn(kBtnStickL);
                if (hasr(9)) pb |= btn(kBtnStickR);
                if (hasr(11)) pb |= btn(kBtnUp);
                if (hasr(12)) pb |= btn(kBtnDown);
                if (hasr(13)) pb |= btn(kBtnLeft);
                if (hasr(14)) pb |= btn(kBtnRight);
            } else {
                map_face(has(0), has(1), has(2), has(3));
                if (has(9)) pb |= btn(kBtnL);
                if (has(10)) pb |= btn(kBtnR);
                if (has(6)) pb |= btn(kBtnPlus);
                if (has(4)) pb |= btn(kBtnMinus);
                if (has(7)) pb |= btn(kBtnStickL);
                if (has(8)) pb |= btn(kBtnStickR);
                if (has(11)) pb |= btn(kBtnUp);
                if (has(12)) pb |= btn(kBtnDown);
                if (has(13)) pb |= btn(kBtnLeft);
                if (has(14)) pb |= btn(kBtnRight);
            }
            if (raw.axes[4] > 8000) pb |= btn(kBtnZL);
            if (raw.axes[5] > 8000) pb |= btn(kBtnZR);
            // sticks: keep the largest deflection any pad reports, so a second (silent) pad cannot zero a real one
            if (raw.axes[0] * raw.axes[0] > px * px) px = raw.axes[0];
            { const int v = -raw.axes[1]; if (v * v > py * py) py = v; }   // SDL y is down-positive, hid y is up-positive
            if (raw.axes[2] * raw.axes[2] > prx * prx) prx = raw.axes[2];
            { const int v = -raw.axes[3]; if (v * v > pry * pry) pry = v; }
        }
        // The settings page shows these and takes them as the calibrated centre ("Set centre here").
        nxrt::play::publish_raw_left_stick(static_cast<float>(px) / 32767.0f, static_cast<float>(py) / 32767.0f);
        nxrt::play::publish_raw_right_stick(static_cast<float>(prx) / 32767.0f, static_cast<float>(pry) / 32767.0f);
        nxrt::condition_stick(&px, &py, pcfg.ls_center_x, pcfg.ls_center_y, pcfg.stick_deadzone, pcfg.stick_max);
        nxrt::condition_stick(&prx, &pry, pcfg.rs_center_x, pcfg.rs_center_y, pcfg.right_deadzone, 1.0f);
        if (prx || pry) {
            prx = std::clamp(static_cast<int>(std::lround(static_cast<float>(prx) * pcfg.look_sens)), -32767, 32767);
            pry = std::clamp(static_cast<int>(std::lround(static_cast<float>(pry) * pcfg.look_sens)), -32767, 32767);
            if (pcfg.invert_y) pry = -pry;
        }
    }
    // NX_PAD_DEBUG: what the pads report BEFORE the mapping, logged when the raw button mask changes (and every 3 s while a
    // pad is deflected). A pad whose sticks move but whose mask stays 0 is an SDL-level problem (mapping/instance), not ours;
    // a non-zero mask that does not reach the game is our mapping.
    static const bool pad_dbg = host::env("PAD_DEBUG") != nullptr;
    if (pad_dbg && nxrt::input::gamepad_count()) {
        static uint32_t last_mask = 0xffffffffu;
        static uint64_t last_ns = 0;
        static uint32_t shown = 0;
        const uint64_t now = nxrt::platform::ticks_ns();
        const bool moved = px || py || prx || pry;
        if (raw_buttons != last_mask || (moved && now - last_ns > 3000000000ull)) {
            last_mask = raw_buttons;
            last_ns = now;
            if (shown++ < 400)
                NXLOG_I("input", "pad raw: mask=0x%x (unmapped 0x%x) pads=%zu mapped=0x%llx sticks %d,%d %d,%d",
                        raw_buttons, raw_unmapped, nxrt::input::gamepad_count(), static_cast<unsigned long long>(pb), px, py, prx, pry);
        }
    }
    // NX_PAD_SWAP=1: diagnostic. Map the four face buttons onto the four direction bits, so "pressing A moves the cursor up"
    // tells a pad that never arrives apart from a guest that ignores bits 0..3.
    // NX_PAD_ALL=1: diagnostic. Any face button also sets EVERY button bit 0..15, so one press tells "the guest's confirm bit is
    // somewhere in 0..15" apart from "the guest never looks at this field".
    static const bool pad_all = host::env("PAD_ALL") != nullptr;
    if (pad_all && (pb & (btn(kBtnA) | btn(kBtnB) | btn(kBtnX) | btn(kBtnY)))) pb |= 0xffffffull;   // 0..23: buttons and stick directions
    static const bool pad_swap = host::env("PAD_SWAP") != nullptr;
    if (pad_swap) {
        const uint64_t face = pb & (btn(kBtnA) | btn(kBtnB) | btn(kBtnX) | btn(kBtnY));
        if (face & btn(kBtnA)) pb |= btn(kBtnUp);
        if (face & btn(kBtnB)) pb |= btn(kBtnDown);
        if (face & btn(kBtnX)) pb |= btn(kBtnLeft);
        if (face & btn(kBtnY)) pb |= btn(kBtnRight);
    }
    {
        static nxrt::input::MenuPointer pointer;
        static std::vector<nxrt::input::Part> parts;
        nxrt::input::MenuPointer::In in;
        in.ms = ::GetTickCount64();
        in.ours = focused && !menu_blocked;
        in.left = (mouse_held & 1u) != 0;
        in.right = (mouse_held & 2u) != 0;
        in.other_input = kb || pb || kx || ky || px || py || wheel_step;
        POINT pt{};
        RECT rc{};
        if (in.ours && ::GetCursorPos(&pt) && ::ScreenToClient(static_cast<HWND>(own), &pt) && ::GetClientRect(static_cast<HWND>(own), &rc)) {
            // the menus are in a 16:9 area in the middle of the window
            const float cw = static_cast<float>(rc.right - rc.left), ch = static_cast<float>(rc.bottom - rc.top);
            float pw = 0, ph = 0;
            nxrt::nvn::menu_area(cw, ch, &pw, &ph);
            if (pw > 0) {
                in.x = (static_cast<float>(pt.x) - (cw - pw) * 0.5f) / pw;
                in.y = (static_cast<float>(pt.y) - (ch - ph) * 0.5f) / ph;
                in.inside = in.x >= 0 && in.x < 1 && in.y >= 0 && in.y < 1;
            }
        }
        parts.clear();
        if (menu_parts && pointer.wants_parts(in)) menu_parts(parts);
        const auto o = pointer.poll(in, parts);
        if (o.a) kb |= btn(kBtnA);
        if (o.b) kb |= btn(kBtnB);
        kb |= o.buttons;
        if (o.dx) kx = 32767 * o.dx;
        if (o.dy) ky = 32767 * o.dy;
        using Event = nxrt::input::MenuPointer::Event;
        if (o.event != Event::None) {
            static const char* const kSay[] = {"", "click on the selected entry", "click on another entry", "click beside the entries: ignored",
                                               "click with no entry here: A", "the entry is selected: A", "the menu did not follow the pointer",
                                               "click on an arrow", "click on an arrow that is off: ignored", "click in the other pane", "click on a button shown on screen",
                                               "back to the pane under the pointer"};
            const auto& e = o.entry;
            NXLOG_I("mouse", "%s at %.3f,%.3f (entry %llx box %.3f,%.3f-%.3f,%.3f, selected %llx, group %llx)", kSay[static_cast<int>(o.event)], in.x, in.y,
                    static_cast<unsigned long long>(e.row), e.box.x0, e.box.y0, e.box.x1, e.box.y1, static_cast<unsigned long long>(e.selected_row),
                    static_cast<unsigned long long>(e.group));
            if (o.buttons) NXLOG_I("mouse", "buttons %llx", static_cast<unsigned long long>(o.buttons));
            static int dumps = 0;
            if (menu_dump && (o.event == Event::ClickPlain || o.event == Event::ClickNowhere || o.event == Event::GaveUp || o.event == Event::OtherPane ||
                              o.event == Event::Button) && dumps++ < 40)
                menu_dump();
        }
    }
    const uint64_t b_all = kb | pb;
    const int sx = kx ? kx : px, sy = ky ? ky : py, rx = klx ? klx : prx, ry = kly ? kly : pry;
    if (b_all) nxrt::fast_start::end("a button was pressed");
    const uint64_t menu_mask = nxrt::play::note_external_pad(b_all, sx, sy, rx, ry);
    if (menu_blocked) return;
    const uint64_t b = b_all & ~menu_mask;
    if (!b && !sx && !sy && !rx && !ry) return;
    // player 1 and the handheld entry the service also fills: some games ask for both
    for (uint32_t slot : {0u, 9u}) {
        NpadInput &p = out.npad[slot];
        p.buttons |= b;
        if (sx || sy) { p.left.x = sx; p.left.y = sy; }
        if (rx || ry) { p.right.x = rx; p.right.y = ry; }
    }
}

}  // namespace nxrt::host
