// SPDX-License-Identifier: GPL-3.0-or-later
// Scripted presses and recorded routes (input_script.h). From weile10000/xc2-ns2-recomp (GPL-3.0).
#include "input_script.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "host_internal.h"
#include "nxrt/log.h"

namespace nxrt::host {

// A route is the input of one run written down: NX_ROUTE_OUT=<file> records what the game saw (one line per change,
// milliseconds since the recorder started), NX_ROUTE=<file> plays it back. Comparing two builds needs the same scene,
// and the same buttons at the same milliseconds is what gets there: two runs of the same NX_PRESS script landed 4100
// and 736 draws/frame apart on 2026-11-20.
//
//   +1200 A            press A at 1.2 s
//   -1450 A            release A at 1.45 s
//   L3000 0 32767      left stick to (0, 32767) at 3.0 s, held until the next L/R line
namespace route {
struct Bit { const char *name; uint64_t bit; };
const Bit kBits[] = {{"A", nxrt::hid::btn(nxrt::hid::kBtnA)},     {"B", nxrt::hid::btn(nxrt::hid::kBtnB)},
                     {"X", nxrt::hid::btn(nxrt::hid::kBtnX)},     {"Y", nxrt::hid::btn(nxrt::hid::kBtnY)},
                     {"PLUS", nxrt::hid::btn(nxrt::hid::kBtnPlus)}, {"MINUS", nxrt::hid::btn(nxrt::hid::kBtnMinus)},
                     {"L", nxrt::hid::btn(nxrt::hid::kBtnL)},     {"R", nxrt::hid::btn(nxrt::hid::kBtnR)},
                     {"ZL", nxrt::hid::btn(nxrt::hid::kBtnZL)},   {"ZR", nxrt::hid::btn(nxrt::hid::kBtnZR)},
                     {"DPD", nxrt::hid::btn(nxrt::hid::kBtnDown)}, {"DPU", nxrt::hid::btn(nxrt::hid::kBtnUp)},
                     {"DPL", nxrt::hid::btn(nxrt::hid::kBtnLeft)}, {"DPR", nxrt::hid::btn(nxrt::hid::kBtnRight)},
                     {"LSTICK", nxrt::hid::btn(nxrt::hid::kBtnStickL)}, {"RSTICK", nxrt::hid::btn(nxrt::hid::kBtnStickR)}};
struct Rec {
    std::mutex mu;
    FILE *f = nullptr;
    bool init = false;
    std::chrono::steady_clock::time_point t0;
    uint64_t btn = 0;
    int32_t lx = 0, ly = 0, rx = 0, ry = 0;
};
Rec &rec() {
    static Rec r;
    return r;
}
// One origin for recording and playback, set when the input source goes live in main: the hid service only samples
// the source once the game asks for input (about 6 s in), so a recorder that started its own clock at the first
// sample wrote +880 for a press scheduled at 7 s, and a playback that started at its thread's start fired 6 s early.
std::chrono::steady_clock::time_point g_route_t0;
long long ms_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
}
struct Ev { long long ms = 0; char kind = 'B'; bool down = false; uint64_t bit = 0; int32_t x = 0, y = 0; };
}  // namespace route

void route_record(const nxrt::hid::InputSnapshot &s) {
    static const char *path = [] {
        const char *p = host::env("ROUTE_OUT");
        return (p && *p) ? p : nullptr;
    }();
    if (!path) return;
    route::Rec &r = route::rec();
    std::lock_guard<std::mutex> lk(r.mu);
    const uint64_t buttons = s.npad[0].buttons;
    const int32_t lx = s.npad[0].left.x, ly = s.npad[0].left.y, rx = s.npad[0].right.x, ry = s.npad[0].right.y;
    if (!r.init) {
        r.init = true;
        r.t0 = std::chrono::steady_clock::now();
        r.f = std::fopen(path, "wb");
        if (r.f) std::fprintf(r.f, "# nx route v1, recorded by NX_ROUTE_OUT; play it with NX_ROUTE\n");
        // What is held already is written below, against the nothing-held state a replay starts from.
    }
    if (!r.f) return;
    const long long ms = route::ms_since(route::g_route_t0);
    for (const route::Bit &b : route::kBits)
        if ((buttons ^ r.btn) & b.bit) std::fprintf(r.f, "%c%lld %s\n", (buttons & b.bit) ? '+' : '-', ms, b.name);
    r.btn = buttons;
    if (lx != r.lx || ly != r.ly) { std::fprintf(r.f, "L%lld %d %d\n", ms, lx, ly); r.lx = lx; r.ly = ly; }
    if (rx != r.rx || ry != r.ry) { std::fprintf(r.f, "R%lld %d %d\n", ms, rx, ry); r.rx = rx; r.ry = ry; }
    std::fflush(r.f);   // a route whose run ends with the window closed still has its tail on disk
}

// Reads the file and drives the source on its own thread. Unknown lines are skipped (a route is data, not a program).
void route_start(const std::shared_ptr<nxrt::hid::ManualInputSource> &src, const char *path) {
    FILE *f = std::fopen(path, "rb");
    if (!f) {
        std::fprintf(stderr, "route: cannot open %s\n", path);
        return;
    }
    std::vector<route::Ev> evs;
    char line[512];
    while (std::fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p || *p == '#' || *p == '\r' || *p == '\n') continue;
        route::Ev e;
        if (*p == '+' || *p == '-') {          // a button edge
            e.down = *p == '+';
            char name[32] = {};
            if (std::sscanf(p + 1, "%lld %31s", &e.ms, name) != 2) continue;
            for (const route::Bit &b : route::kBits)
                if (!std::strcmp(b.name, name)) e.bit = b.bit;
            if (!e.bit) continue;
        } else if (*p == 'L' || *p == 'R') {   // a stick position
            e.kind = *p;
            if (std::sscanf(p + 1, "%lld %d %d", &e.ms, &e.x, &e.y) != 3) continue;
        } else {
            continue;
        }
        evs.push_back(e);
    }
    std::fclose(f);
    long long delay = 0;
    if (const char *d = host::env("ROUTE_DELAY")) delay = std::atoll(d);
    std::fprintf(stderr, "route: %zu events from %s, starting at +%lld ms\n", evs.size(), path, delay);
    std::thread([src, evs, delay] {
        const auto start = route::g_route_t0;
        for (const route::Ev &e : evs) {
            std::this_thread::sleep_until(start + std::chrono::milliseconds(delay + e.ms));
            if (e.kind == 'B') {
                if (e.down) src->press(0, e.bit);
                else src->release(0, e.bit);
            } else {
                src->stick(0, e.kind == 'R', e.x, e.y);
            }
        }
    }).detach();
}

void route_origin(std::chrono::steady_clock::time_point t0) { route::g_route_t0 = t0; }

void press_start(const std::shared_ptr<nxrt::hid::ManualInputSource>& src, const char* press) {
    std::thread([src, spec = std::string(press)] {
        // A button press at <t> is held 120 ms. A stick deflection (RSU/RSD/RSL/RSR/LSU/...) takes "<t>+<seconds>": held that
        // long and then centred. Without a window focus nothing can be driven by the keyboard, so this is how a run tilts the
        // camera on its own (a bug that only shows at a camera angle has to be reproducible in a scripted run).
        struct Ev { uint64_t at_ms; uint64_t btn; int stick; int32_t x, y; double hold_ms; };
        std::vector<Ev> evs;
        size_t i = 0;
        while (i < spec.size()) {
            size_t j = spec.find_first_of(",; ", i);
            if (j == std::string::npos) j = spec.size();
            std::string item = spec.substr(i, j - i);
            i = j + 1;
            if (item.empty()) continue;
            const size_t at = item.find_first_of("@#");
            if (at == std::string::npos) continue;
            const std::string name = item.substr(0, at);
            const double when = std::atof(item.c_str() + at + 1);
            double hold = 0.12;
            if (const size_t plus = item.find('+', at); plus != std::string::npos) hold = std::atof(item.c_str() + plus + 1);
            const uint64_t ms = static_cast<uint64_t>(when * (item[at] == '@' ? 1000.0 : 16.0));
            uint64_t bit = ~0ull;
            int stick = -1;
            int32_t sx = 0, sy = 0;
            if (name == "RSU") { stick = 1; sy = 32767; }
            else if (name == "RSD") { stick = 1; sy = -32767; }
            else if (name == "RSL") { stick = 1; sx = -32767; }
            else if (name == "RSR") { stick = 1; sx = 32767; }
            else if (name == "LSU") { stick = 0; sy = 32767; }
            else if (name == "LSD") { stick = 0; sy = -32767; }
            else if (name == "LSL") { stick = 0; sx = -32767; }
            else if (name == "LSR") { stick = 0; sx = 32767; }
            else if (name == "A") bit = nxrt::hid::btn(nxrt::hid::kBtnA);
            else if (name == "B") bit = nxrt::hid::btn(nxrt::hid::kBtnB);
            else if (name == "X") bit = nxrt::hid::btn(nxrt::hid::kBtnX);
            else if (name == "Y") bit = nxrt::hid::btn(nxrt::hid::kBtnY);
            else if (name == "PLUS") bit = nxrt::hid::btn(nxrt::hid::kBtnPlus);
            else if (name == "MINUS") bit = nxrt::hid::btn(nxrt::hid::kBtnMinus);
            else if (name == "L") bit = nxrt::hid::btn(nxrt::hid::kBtnL);
            else if (name == "R") bit = nxrt::hid::btn(nxrt::hid::kBtnR);
            else if (name == "ZL") bit = nxrt::hid::btn(nxrt::hid::kBtnZL);
            else if (name == "ZR") bit = nxrt::hid::btn(nxrt::hid::kBtnZR);
            else if (name == "DPD") bit = nxrt::hid::btn(nxrt::hid::kBtnDown);
            else if (name == "DPU") bit = nxrt::hid::btn(nxrt::hid::kBtnUp);
            else if (name == "DPL") bit = nxrt::hid::btn(nxrt::hid::kBtnLeft);
            else if (name == "DPR") bit = nxrt::hid::btn(nxrt::hid::kBtnRight);
            if (bit != ~0ull) evs.push_back({ms, bit, -1, 0, 0, hold * 1000.0});
            else if (stick >= 0) evs.push_back({ms, 0, stick, sx, sy, hold * 1000.0});
        }
        std::sort(evs.begin(), evs.end(), [](const Ev& a, const Ev& b) { return a.at_ms < b.at_ms; });
        const auto start = std::chrono::steady_clock::now();
        for (const Ev& e : evs) {
            std::this_thread::sleep_until(start + std::chrono::milliseconds(e.at_ms));
            if (e.stick < 0) {
                src->press(0, e.btn);
                std::this_thread::sleep_for(std::chrono::milliseconds(120));
                src->release(0, e.btn);
                std::fprintf(stderr, "input: pressed button 0x%llx at %llu ms\n", (unsigned long long)e.btn,
                             (unsigned long long)e.at_ms);
            } else {
                src->stick(0, e.stick == 1, e.x, e.y);
                std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(e.hold_ms)));
                src->stick(0, e.stick == 1, 0, 0);
                std::fprintf(stderr, "input: %s stick (%d,%d) held %.0f ms at %llu ms\n", e.stick == 1 ? "right" : "left",
                             e.x, e.y, e.hold_ms, (unsigned long long)e.at_ms);
            }
        }
    }).detach();
    std::fprintf(stderr, "scripted input armed: %s\n", press);
}

}  // namespace nxrt::host
