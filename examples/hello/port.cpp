// SPDX-License-Identifier: GPL-3.0-or-later
// A port's own code at its smallest: who the program is. Copy this folder to start a port (docs/GETTING_STARTED.md).
#include "nxrt/game.h"
#include "nxrt/game_modules.h"

namespace {

const nxrt::game::Info kInfo = [] {
    nxrt::game::Info i;
    i.id = "hello";
    i.title = "Hello";
    i.platform = nxrt::game::Platform::Switch1;
    i.program_id = 0x0100000000001000ull;
    return i;
}();

}  // namespace

nxrt::host::Game nxrt_game() {
    nxrt::host::Game g;
    g.register_game = [] { nxrt::game::set_current(&kInfo); };
    g.entry = "main";          // one module, no rtld; a game's process starts in rtld, the default
    return g;
}
