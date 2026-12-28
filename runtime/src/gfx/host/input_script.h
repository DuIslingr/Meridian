// SPDX-License-Identifier: GPL-3.0-or-later
// Runs without a person: scripted presses and recorded routes.
#pragma once
#include <chrono>
#include <memory>

#include "nxrt/input_source.h"

namespace nxrt::host {
// NX_PRESS="A@12.5,LSU@20+3": button at a time in seconds (@) or 16 ms frames (#), held 0.12 s; sticks RSU RSD RSL RSR LSU LSD LSL LSR with +seconds.
void press_start(const std::shared_ptr<hid::ManualInputSource>& src, const char* script);
void route_origin(std::chrono::steady_clock::time_point t0);   // the clock recording and playback share
void route_record(const hid::InputSnapshot& s);
void route_start(const std::shared_ptr<hid::ManualInputSource>& src, const char* path);
}  // namespace nxrt::host
