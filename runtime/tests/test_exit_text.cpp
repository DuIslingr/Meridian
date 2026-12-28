// SPDX-License-Identifier: GPL-3.0-or-later
// What the launcher says about a game that ended badly (nxrt/exit_text.h).
#include "test_framework.h"

#include "nxrt/diag.h"
#include "nxrt/eh.h"
#include "nxrt/exit_text.h"

NXTEST_GROUP(exit_text)

using nxrt::exit_code_text;

NXTEST(ends_that_need_no_message_have_none) {
    for (uint32_t code : {0u, 1u, 2u, 0xC000013Au, 0x40010004u}) CHECK(exit_code_text(code, "r", false).empty());
}

NXTEST(bad_ends_are_named_with_their_code_and_report) {
    const auto has = [](const std::string& s, const char* w) { return s.find(w) != std::string::npos; };
    const std::string crash = exit_code_text(nxrt::CrashOptions{}.exit_code, "game_crash.txt", true);
    CHECK_MSG(has(crash, "It crashed.") && has(crash, "Exit code: 4\n") && has(crash, "Crash report: game_crash.txt"), crash);
    const std::string old_report = exit_code_text(0xC0000409u, "game_crash.txt", false);      // the file is of an earlier run
    CHECK_MSG(has(old_report, "0xC0000409") && has(old_report, "memory was damaged") && !has(old_report, "game_crash.txt"), old_report);
    CHECK(has(exit_code_text(static_cast<uint32_t>(nxrt::eh::kTerminateExitCode), "", false), "gave up"));
    CHECK(has(exit_code_text(0xC0000135u, "", false), "DLL"));
    CHECK(has(exit_code_text(77, "", false), "Exit code: 77"));
    CHECK(has(exit_code_text(0xC0123456u, "", false), "Windows error"));
}
