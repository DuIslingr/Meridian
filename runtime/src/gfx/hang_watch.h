// SPDX-License-Identifier: GPL-3.0-or-later
// Waits for the graphics card that end. Some drivers never report a card that stopped: a wait without a limit is a frozen window then.
#pragma once
#include <chrono>

#include "nxrt/gfx.h"

namespace nxrt::gfx {

// One wait, looked at in slices of a second or two. `where` names it in the log.
class HangWatch {
public:
    HangWatch(Device& dev, const char* where) : dev_(dev), where_(where) {}
    // The card finished something, or has not been given the work yet.
    void progress() { since_ = std::chrono::steady_clock::now(); }
    // After a slice that ran out: true when the device is lost, or counts as lost from now on because nothing has moved for
    // [gfx] gpu_hang_s seconds (120; 0: never).
    bool lost();

private:
    Device& dev_;
    const char* where_;
    std::chrono::steady_clock::time_point since_ = std::chrono::steady_clock::now();
    bool told_ = false;
};

// vk_device.cpp: after the device's functions were loaded.
void drop_features_without_functions(DeviceFeatures& f);

}  // namespace nxrt::gfx
