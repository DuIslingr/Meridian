// SPDX-License-Identifier: GPL-3.0-or-later
// Who the program is. The modules it loads need nothing here: CMakeLists.txt names their files, and the build does the rest.
#include "nxrt/game.h"
#include "nxrt/game_modules.h"

namespace {

const nxrt::game::Info kInfo = [] {
    nxrt::game::Info i;
    i.id = "modules";
    i.title = "Modules";
    i.platform = nxrt::game::Platform::Switch1;
    i.program_id = 0x0100000000001001ull;
    return i;
}();

}  // namespace

nxrt::host::Game nxrt_game() {
    nxrt::host::Game g;
    g.register_game = [] { nxrt::game::set_current(&kInfo); };
    g.entry = "main";          // one module, no rtld; a game's process starts in rtld, the default
    return g;
}
