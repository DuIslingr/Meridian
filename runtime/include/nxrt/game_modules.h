// SPDX-License-Identifier: GPL-3.0-or-later
// What nxrt_add_game() (cmake/NxrtGame.cmake) writes for a port, and the one function a port gives back.
#pragma once
#include "nxrt/host.h"

namespace nxrt::host {
extern const Module kGameModules[];   // the game's recompiled modules
extern const int kGameModuleCount;
extern const ro::Nro* const kGameNros;   // the modules it loads while it runs; null without any. A port with a main() of its own: ro::declare()
extern const int kGameNroCount;
}  // namespace nxrt::host

// The port: its facts, hooks and defaults. The generated main() fills in the module table and runs it.
nxrt::host::Game nxrt_game();
