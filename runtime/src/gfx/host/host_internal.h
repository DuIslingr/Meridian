// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>

namespace nxrt::host {
// An environment variable of the host: NX_<what>, else <the game's prefix>_<what> (host::Game::env_prefix). Null when neither is set.
const char* env(const char* what);
bool run_shader_prepare(bool interactive, bool force, const std::string& programs_file, bool* cancelled = nullptr);
}  // namespace nxrt::host
