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

### Modules the game loads while it runs

Some games keep a part of their code in `.nro` files and load it when they need it. That code has to be translated beforehand too:

```cmake
nxrt_add_game(my_port EXEFS "${EXEFS}" NROS "${ROMFS}" SOURCES port.cpp)
```

`NROS` takes files, and folders that are searched for them, such as the game's extracted RomFS. Nothing else is needed: the runtime finds the
translation when the game loads the file. A game that loads a module the port was built without says so in the log, with the module's name. When
the module is inside one of the game's own archives, start the game with `NXRT_RO_SAVE_UNKNOWN=<folder>`: it is written there, and the folder can
be added to `NROS`. Sites and lifter settings work as for the other modules, under the name `nro_<file name>`. A port with its own `main()` calls
`nxrt::ro::declare(kGameNros, kGameNroCount)` after it has mapped the other modules. `examples/modules` is a small program that does all this.

## The port's own file

`examples/hello/port.cpp` is the smallest one. It defines `nxrt_game()`, which fills in an `nxrt::host::Game` (`runtime/include/nxrt/host.h`):

- `register_game`: registers the facts of the game, an `nxrt::game::Info` (`runtime/include/nxrt/game.h`): name, program id, console, languages. Required.
- `configure`: defaults for settings (`nxrt::host::set_defaults`). The player's own choices win.
- `hooks`: the modules are mapped and not linked yet; the place to attach functions to the sites.
- `started`: the main thread exists.

## Sites

`sites/sites-<module>.txt` tells the recompiler which addresses the port hooks or changes. `recomp/nxrecomp/program.py` (`load_sites`) reads it and
describes the kinds of line. A site must be there before the game is lifted: a hook at any other address is not reached.

A function nothing in the module's tables or code refers to can be missed by the lifter. When a game calls one, the program stops with a message and adds
it to `<program>_missed.txt` beside itself. Build again: `nxrt_add_game` takes the file into account (elsewhere: `nxrecomp_add_module(... MISSED <file>)` or
`nxrecomp lift --missed <file>`). Lines of another build of the module are left out.

## Starting it

    my_port --exefs <folder> [--gfx window|headless] [--log <file>] [--prepare-shaders]

The log names every call that has no answer yet. That list is the work of a new port.

## Moving a port from nxrt

Lifted modules keep their format (`NXRECOMP_ABI_VERSION` 3), so a port links with the modules it already has. Lift them again to get the
recompiler's fixes. Then look at these:

- **A port with its own `main()`:** `nxrt_add_game(... NO_MAIN ...)`. Such a port keeps its start code, or moves to `nxrt::host::run`.
- **Xenoblade games:** call `nxrt::monolith::install_archives()` in `register_game` and link `nxrt_monolith`. The archives are not in the base any more.
- **Lifter settings of a game** (`recomp/games/<name>/config.py`) belong to the port: pass the file as `CONFIG`.
- **`Info::settings_section`:** the ini section of the game's own settings.
- **`Info::merged_addons`, `Info::other_editions`:** add-on content the edition already contains, and program ids of other editions, whose mods are for this game too.
- **`Info::upscale_in_compute`:** the game computes its picture's last pass in a compute shader, and the upscaler has to look there (Xenoblade X).
- **`Info::no_movies_default`:** films are off until the player asks for them.
- **Sliders of the settings menu** for one game's values come from the port.
- **Defaults a port no longer sets:** `[nvn] gob_switch1` (a game's device asks for the Switch 1's texture layout itself), `front_face_mode`
  (0, the console's rule), `mirror_capture`, `present_ahead` and `snapshot_instances` (`auto`). A port that sets them keeps its values.
- **Renamed:** `XC2_DLSS_MIN_SCALE` is `[dlss] min_scale`, `XC2_DLSS_SCALE` is `[dlss] optimal_scale`.
- **GPU timestamps** a game reads count at the console's 614.4 MHz.
- Saves, settings, shader caches and pipeline caches of the old runtime are read as they are.

## Giving it to players

A build contains the game's code and must not be passed on. A release holds the port's own files, and each player builds the game from their own
copy: [RECOMPLAUNCHER.md](RECOMPLAUNCHER.md) has the program and the packer for that.
