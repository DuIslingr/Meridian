// SPDX-License-Identifier: GPL-3.0-or-later
// A made-up game for the runtime's own tests: names and title facts, no hooks. The tests of the base must pass with it, so nothing in the base
// may need a real game (docs/GAME_BOUNDARY.md). Tests that need other facts register an Info of their own for their duration.
#include <cstdlib>
#include <cstring>

#include "nxrt/game.h"
#include "nxrt/services.h"

#ifdef NXRT_FIXTURE_PLAY
#include "nxrt/play_defaults.h"
const nxrt::play::GamePlay& fixture_play();
const nxrt::play::GameDefaults& fixture_play_defaults();   // fixture_play.cpp
// A port has only runtime/include: the types of its table must be complete with this header alone.
static_assert(sizeof(nxrt::play::GameDefaultAddition) && sizeof(nxrt::play::GameDefaultChange) && sizeof(nxrt::play::GameVocabulary));
#endif

namespace {
void title_defaults(nxrt::services::TitleProfile& p) {
    const nxrt::game::Info& g = nxrt::game::info();
    p.program_id = g.program_id;
    p.name = g.title;
    p.display_version = g.version;
    p.supported_languages = g.languages;
}
}  // namespace

const nxrt::game::Info& fixture_game_info() {
    static const nxrt::game::Info info = [] {
        nxrt::game::Info g;
        g.id = "fixture";
        g.title = "Fixture Game";
        g.product = "Fixture Game PC";
        g.short_title = "Fixture";
        g.program_id = 0x0100000000010000ull;
        g.version = "1.0.0";
        g.languages = 1u << 0 | 1u << 1 | 1u << 2 | 1u << 3;   // Japanese, American English, French, German
        // the console: Switch 2, or NXRT_TEST_PLATFORM=Switch1 in the environment; the suite must pass with both
        const char* console = std::getenv("NXRT_TEST_PLATFORM");
        g.platform = console && !std::strcmp(console, "Switch1") ? nxrt::game::Platform::Switch1 : nxrt::game::Platform::Switch2;
        g.exe_name = "fixture.exe";
        g.setup_exe_name = "fixture_setup.exe";
        g.launcher_ini = "fixture_launcher.ini";
        g.game_ini = "fixture.ini";
        g.shader_pack = "shader_cache.fixtureshc";
        g.save_folder = "FixtureRecomp";
        g.title_defaults = &title_defaults;
#ifdef NXRT_FIXTURE_PLAY
        g.play_defaults = &fixture_play_defaults();
        g.play = &fixture_play();
#endif
        return g;
    }();
    return info;
}

void nxrt_register_game_fixture() { nxrt::game::set_current(&fixture_game_info()); }
#ifdef NXRT_FIXTURE_DATA
void nxrt_register_game_fixture_data() { nxrt_register_game_fixture(); }
#elif !defined(NXRT_FIXTURE_PLAY)
void nxrt_register_game_fixture_core() { nxrt_register_game_fixture(); }
#endif
