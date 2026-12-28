# Making a port

A port is a small CMake project: Meridian, a file that says which game it is, and the player's own copy of the game.

    my-port/
      meridian/          this repository, as a submodule
      CMakeLists.txt
      port.cpp
      sites/             optional: the places your port hooks or patches

## The build

```cmake
cmake_minimum_required(VERSION 3.25)
project(my_port C CXX)
add_subdirectory(meridian)
nxrt_add_game(my_port EXEFS "${EXEFS}" SOURCES port.cpp SITES "${CMAKE_CURRENT_SOURCE_DIR}/sites")
```

`EXEFS` is the folder with the game's extracted, decrypted program files (`rtld`, `main`, `subsdk0`..., `sdk`). They are lifted as part of the
build, which takes a while for a full game. `LIBRARIES <dir>` uses modules an earlier build lifted. All options are at the top of
`cmake/NxrtGame.cmake`.

## The port's own file

`examples/hello/port.cpp` is the smallest one. It defines `nxrt_game()`, which fills in an `nxrt::host::Game` (`runtime/include/nxrt/host.h`):

- `register_game`: registers the facts of the game, an `nxrt::game::Info` (`runtime/include/nxrt/game.h`): name, program id, console, languages. Required.
- `configure`: defaults for settings (`nxrt::host::set_defaults`). The player's own choices win.
- `hooks`: the modules are mapped and not linked yet; the place to attach functions to the sites.
- `started`: the main thread exists.

## Sites

`sites/sites-<module>.txt` tells the recompiler which addresses the port hooks or changes. `recomp/nxrecomp/program.py` (`load_sites`) reads it and
describes the kinds of line. A site must be there before the game is lifted: a hook at any other address is not reached.

## Starting it

    my_port --exefs <folder> [--gfx window|headless] [--log <file>] [--prepare-shaders]

The log names every call that has no answer yet. That list is the work of a new port.

## Moving a port from nxrt

Lifted modules keep their format (`NXRECOMP_ABI_VERSION` 3), so a port links with the modules it already has. Lift them again to get the
recompiler's fixes. Then look at these:

- **Xenoblade games:** call `nxrt::monolith::install_archives()` in `register_game` and link `nxrt_monolith`. The archives are not in the base any more.
- **`Info::settings_section`:** the ini section of the game's own settings.
- **`Info::merged_addons`, `Info::other_editions`:** add-on content the edition already contains, and program ids of other editions, whose mods are for this game too.
- **Sliders of the settings menu** for one game's values come from the port.
- **A game that uses the Switch 1's texture layout on the Switch 2** (all four Xenoblade games) needs `[nvn] gob_switch1=1`.
- `nxrt::host::run` replaces the port's own start code. A port can keep its own.
