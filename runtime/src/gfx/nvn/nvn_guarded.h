// SPDX-License-Identifier: GPL-3.0-or-later
// Work on a background thread that may run out of memory: an exception that leaves a thread ends the game. The work is given up instead, and
// whoever waits for it is told so by the code behind the call.
#pragma once
#include <atomic>
#include <exception>

#include "nxrt/log.h"

namespace nxrt::nvn::be {

template <class F>
bool guarded(const char* what, F&& work) {
    try {
        work();
        return true;
    } catch (const std::exception& e) {
        static std::atomic<int> told{0};
        if (told.fetch_add(1, std::memory_order_relaxed) < 10) NXLOG_W("nvn", "%s failed (%s): given up", what, e.what());
        return false;
    }
}

}  // namespace nxrt::nvn::be
