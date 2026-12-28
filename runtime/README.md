# The runtime

`nxrt` is the part of Meridian a game runs on: the Horizon OS layer (kernel calls, services, files, saves, input, sound, films) and the graphics layer
(NVN and NVN2 on Vulkan). It names no game: what a game needs to say about itself goes through `nxrt::game::Info`
([docs/GAME_BOUNDARY.md](docs/GAME_BOUNDARY.md)). It runs on 64-bit x86 Linux and Windows. Building it is in the [main README](../README.md), making a port in
[docs/GETTING_STARTED.md](../docs/GETTING_STARTED.md).

## Folders

| Folder | Contents |
|---|---|
| `include/nxrt` | What a port may use. `host.h` starts a game, `game.h` describes it, `hooks.h` attaches code to it, `config.h` reads settings |
| `src/core` | Start-up, the registry of lifted modules, calls between them, hooks, the Windows calls the Linux build needs |
| `src/kernel` | Handles, supervisor calls, threads and their placing on the host's cores, synchronisation, time |
| `src/mem`, `src/loader` | The game's address space; NSO and ELF loading and linking |
| `src/eh` | The game's C++ exceptions |
| `src/ipc`, `src/services` | The message format and the system services |
| `src/os` | nn::os objects the host answers itself |
| `src/media` | Film and sound decoders |
| `src/gfx` | Window, input, settings menu, start of a game (`host/`), NVN on Vulkan (`nvn/`), upscaling and picture effects (`extras/`) |
| `src/timestep` | Frame rates above the game's own |
| `src/diag` | Settings, log, crash and freeze reports |
| `apps` | The Windows launcher |
| `tests` | The test programs; `tests/lift` lifts small programs and runs them, `tests/fixture_game` is a stand-in game |
| `docs` | [CONFIG.md](docs/CONFIG.md) every setting, [GAME_BOUNDARY.md](docs/GAME_BOUNDARY.md), [PROVENANCE.md](docs/PROVENANCE.md) where each file comes from, facts about NVN and the services |

## Address space

Guest addresses are host addresses (`include/nxrt/memory.h`).

| Region | Base |
|---|---|
| The game's main module | `0x7100000000` |
| Functions the host answers | `0x7400000000` |
| Its other modules | `0x7500000000` |
| Heap | `0x7800000000` |
| Views of the heap | `0x7A00000000` |
| Thread stacks | `0x7C00000000` |
| Kernel objects and shared memory | `0x7E00000000` |

## How the parts meet

- **Lifted modules** register a table of their functions and are refused if they were made for another `NXRECOMP_ABI_VERSION`. A call to an address goes
  through a table of all functions; an import resolves to another module, then to a function of the host, then to one that logs its name.
- **Every guest thread is a host thread.** The console's three application cores are mapped onto host cores.
- **NVN calls are recorded** on the game's threads and replayed by one render thread. Shaders come from the game's own programs through
  `tools/shader-converter`.
- **Settings** come from `nxrt.ini`, and a variable `NXRT_<SECTION>_<KEY>` in the environment wins over it.
- **What is missing says so:** a service command or import without an answer is logged with its name the first times it is called.
