// SPDX-License-Identifier: GPL-3.0-or-later
// The host: everything between main() and the game's first instruction, the same for every game.
//
//   int main(int argc, char** argv) { return nxrt::host::run(argc, argv, kGame); }
//
// run() does what Horizon's loader does for a new process, with a window around it:
//   1. registers the game's facts (nxrt/game.h), starts the runtime, reads the player's settings,
//   2. opens the window, the Vulkan device and the NVN back end, and prepares the known shaders,
//   3. maps the NSO files of the ExeFS where the recompiled code expects them and hands their function tables to the runtime; keeps the places
//      of the modules the game loads later (nxrt/ro.h) free,
//   4. lets the game put its hooks in (Game::hooks), links the modules,
//   5. turns the calling thread into the guest's main thread and enters the first module.
// A port only fills in Game. nxrt_add_game() (cmake/NxrtGame.cmake) writes the module table and main() as well.
//
//   <game> [--exefs DIR] [--gfx window|headless] [--log FILE] [--entry MODULE]
//          [--prepare-shaders [--force-prepare] [--programs FILE]]
// Environment, each also with the game's own prefix (Game::env_prefix) instead of NX: NX_EXEFS, NX_PRESS (scripted presses), NX_ROUTE and
// NX_ROUTE_OUT (recorded input), NX_NO_INPUT, NX_TOUCH, NX_PAD_DEBUG.
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

#include <nxrecomp/ctx.h>   // NxModule

#include "nxrt/input_source.h"
#include "nxrt/menu_pointer.h"
#include "nxrt/ro.h"

namespace nxrt { class FrameLimiter; }
namespace nxrt::gfx { class Renderer; }

namespace nxrt::host {

// One recompiled module. The recompiler makes nx (its base address and functions) and abi.
struct Module {
    const char* file;        // its name in the ExeFS: rtld, main, subsdk0.., sdk
    const NxModule* nx;
    const uint32_t* abi;
    const char* build_id = nullptr;   // nxmod_<name>_build_id: the program file it was made from. Null (older translations): not checked
};

// What a game's hooks can ask for. Valid until run() returns.
struct Context {
    const Module* modules = nullptr;
    int module_count = 0;
    bool headless = false;
    gfx::Renderer* renderer = nullptr;
    FrameLimiter* limiter = nullptr;
    uint32_t main_thread_handle = 0;                // 0 until started()
    uint64_t base(const char* module) const;        // where a module is mapped; ends the process when the game has none by that name
    bool has(const char* module) const;
};
const Context& context();

enum class Input : uint8_t {
    Live,        // keyboard, mouse and every pad, read by the host: works for a game nothing is known about
    PlayMode,    // play mode's own source with its bindings and mouse aim: needs the game's frame hook (Info::play)
};

struct Game {
    void (*register_game)() = nullptr;              // nxrt::game::set_current(...); called first. Required.
    const Module* modules = nullptr;                // Required, any order
    int module_count = 0;
    const ro::Nro* nros = nullptr;                  // the modules it loads while it runs, if any
    int nro_count = 0;
    const char* entry = "rtld";                     // the module the process starts in
    bool relocates_itself = false;                  // the entry module sorts out its own addresses, as every program made with libnx does
    const char* log_file = nullptr;                 // default: <game id>.log
    const char* exefs = nullptr;                    // where the ExeFS is without --exefs; default: exefs
    const char* env_prefix = nullptr;               // "XC3": XC3_PRESS works like NX_PRESS

    // ---- the game's own steps, each optional ----
    void (*configure)() = nullptr;                  // after the settings are read, before the graphics start: the place for config defaults
    void (*graphics_ready)(const Context&) = nullptr;   // device, renderer and back end exist, no game code is mapped yet
    void (*hooks)(const Context&) = nullptr;        // modules mapped and registered, not linked: hook_add_entry, fn_register, ...
    void (*started)(const Context&) = nullptr;      // the main thread exists; the next thing to run is the game

    // ---- input ----
    Input input = Input::Live;
    bool mouse_touch = false;                       // Input::Live: the mouse is a finger on the touch screen
    void (*menu_parts)(std::vector<input::Part>& out) = nullptr;   // Input::Live: what the menus draw, so the mouse can point at entries
    void (*menu_dump)() = nullptr;                  // writes them to the log
    bool external_frame_boundary = false;           // the game calls play::frame_boundary_tick() itself
};

// Runs the game; returns the process's exit code.
int run(int argc, char** argv, const Game& game);

// Config defaults: sets a key unless the player, the ini or the environment has one.
struct Default { const char* section; const char* key; const char* value; };
void set_defaults(const Default* list, size_t count);
template <size_t N> void set_defaults(const Default (&list)[N]) { set_defaults(list, N); }

}  // namespace nxrt::host
