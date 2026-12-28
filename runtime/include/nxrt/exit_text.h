// SPDX-License-Identifier: GPL-3.0-or-later
// What the exit code of a game that ended badly means, for the person who played it. Header only: the launcher does not link the runtime.
#pragma once
#include <cstdint>
#include <cstdio>
#include <string>

namespace nxrt {

// Empty when there is nothing to explain: a normal end (0), ended from outside such as the Task Manager (1), or a start that failed with a
// message of its own (2). `report` is the crash report's path, `report_is_new` whether this run wrote it.
inline std::string exit_code_text(uint32_t code, const std::string& report, bool report_is_new) {
    if (code <= 2) return {};
    const char* what = nullptr;
    const char* tip = nullptr;
    switch (code) {
        case 3: what = "It stopped itself: it used more memory than its limit, or reached code this build does not have."; break;
        case 4: what = "It crashed."; break;
        case 5: what = "It stopped responding and was ended."; break;
        case 134: what = "The game itself gave up after an error it does not handle."; break;
        case 0xC0000005u: what = "It crashed: a memory access failed."; break;
        case 0xC000001Du:
            what = "It crashed: the processor does not know an instruction.";
            tip = "This build may need a newer processor than this computer has.";
            break;
        case 0xC00000FDu: what = "It crashed: a thread ran out of stack."; break;
        case 0xC0000017u:
        case 0xC000012Du:
            what = "Windows ran out of memory.";
            tip = "Close other programs, or let Windows manage the size of the page file.";
            break;
        case 0xC0000135u:
        case 0xC0000139u:
        case 0xC0000142u:
            what = "It could not start: a DLL is missing, does not fit or failed to start.";
            tip = "Unpack the whole release again, and install the current Microsoft Visual C++ runtime.";
            break;
        case 0xC0000374u:
        case 0xC0000409u:
            what = "It was ended because its memory was damaged.";
            tip = "A program that hooks into games (overlay, recorder, tuning tool) or the graphics driver may be the cause.";
            break;
        case 0xC000013Au: return {};    // Ctrl+C, or its console window was closed
        case 0x40010004u: return {};    // Windows is shutting down or the player signs out
        default: what = code >= 0x80000000u ? "It ended with a Windows error." : "It ended with an error."; break;
    }
    char hex[40];
    std::snprintf(hex, sizeof hex, code > 0xFFFF ? "0x%08X" : "%u", static_cast<unsigned>(code));
    std::string out = std::string("The game ended unexpectedly.\n\n") + what + (tip ? std::string("\n") + tip : std::string()) + "\n\nExit code: " + hex;
    if (report_is_new) out += "\nCrash report: " + report;
    else out += "\nThere is no crash report for this run; the game's log file may say more.";
    return out;
}

}  // namespace nxrt
