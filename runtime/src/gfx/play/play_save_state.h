// SPDX-License-Identifier: GPL-3.0-or-later
// What the settings menu's save button and its message say: unsaved changes, saving, saved, or not saved. The menu hands the settings to the
// game's main thread, which writes the file at its next frame; the state only becomes Saved when that write is reported back.
#pragma once
#include <cstdint>
#include <string>

namespace nxrt::play {

struct SaveState {
    enum class Phase { Clean, Dirty, Saving, Failed };
    Phase phase = Phase::Clean;
    bool saved_once = false;      // a save finished since the menu was first opened
    uint64_t wait_from = 0;       // the save is done when the host's counter is above this
    std::string error;            // Failed: why

    void changed() { phase = Phase::Dirty; }
    void reverted() { phase = Phase::Clean; saved_once = false; }
    void asked(uint64_t host_saves) { phase = Phase::Saving; wait_from = host_saves; }
    // Every frame: `host_saves` is the number of the last finished write (an earlier request's does not count), `host_error` is the last one's error ("" when it was written).
    void poll(uint64_t host_saves, const std::string& host_error) {
        if (phase != Phase::Saving || host_saves <= wait_from) return;
        error = host_error;
        phase = host_error.empty() ? Phase::Clean : Phase::Failed;
        if (host_error.empty()) saved_once = true;
    }
    bool needs_save() const { return phase == Phase::Dirty || phase == Phase::Failed; }
};

}  // namespace nxrt::play
