# Meridian

**A Horizon OS abstraction layer for PC: the common base for native ports of Nintendo Switch and Switch 2 games.**

A port made with Meridian is not an emulator. `nxrecomp` turns a game's program into C++ ahead of time; Meridian then answers everything that
program asks of the console: the kernel, the system services, graphics, sound, input, films, files and saves. It grew out of `nxrt`, the runtime
of many current ports, and collects the fixes those ports made separately. [What it does](#what-it-does) is below; [CREDITS.md](CREDITS.md)
names the projects it comes from.

**Ports made with it:** [Swordfall](https://github.com/DuIslingr/Swordfall) (Xenoblade Chronicles) ·
[Skytide](https://github.com/DuIslingr/Skytide) (Xenoblade Chronicles 2) · [Tenfold](https://github.com/DuIslingr/Tenfold) (Xenoblade Chronicles 3) ·
[Whalefall](https://github.com/DuIslingr/Whalefall) (Xenoblade Chronicles X)

> **Work in progress.** It builds and passes its own tests, and four Xenoblade games run on it. None has been played through on it yet: see
> [Project status](#project-status).

> **No game files are included.** Meridian contains no game's code or assets and no keys. A port needs the player's own legally obtained copy.

## Contents

- [What it does](#what-it-does)
- [Project status](#project-status)
- [What you need](#what-you-need)
- [Getting started](#getting-started)
- [Coming from nxrt](#coming-from-nxrt)
- [Settings](#settings)
- [Reporting a problem](#reporting-a-problem)
- [For developers](#for-developers)
- [Legal](#legal) · [License](#license) · [Credits](#credits)

## What it does

- **[Recompiler](recomp)** - AArch64 to C++, for the processors of both consoles: ARMv8.0, atomics, and the half-precision and dot product
  instructions of the Switch 2. C++ exceptions work. What differs from the console is listed in [recomp/docs/GAPS.md](recomp/docs/GAPS.md).
- **Kernel and services** - threads, memory, synchronisation, inter-process calls, and the system services games use.
- **Graphics** - NVN and the Switch 2's NVN on Vulkan, with resolution scaling, [upscalers](docs/UPSCALERS.md), frame limits and HDR output.
- **[Shader converter](tools/shader-converter)** - the shaders of both consoles to SPIR-V, while playing or ahead of time.
- **Sound, films, input** - the console's audio renderer, Opus, video decoding, controllers, keyboard and mouse.
- **Files** - saves with backups, mods over the game's files, a settings menu inside the game.
- **[Releases](docs/RECOMPLAUNCHER.md)** - a program that builds a port from the player's own copy, by itself or in [RecompLauncher](https://recomplauncher.com).
- **[Add-ons](addons)** for one developer's games, kept out of the base: [`addons/monolith`](addons/monolith) has mods and picture settings for
  Monolith Soft's.

The base knows no game. A port says who it is and which places it hooks; [runtime/docs/GAME_BOUNDARY.md](runtime/docs/GAME_BOUNDARY.md) describes the
border.

## Project status

| | Status |
|---|---|
| Linux (x86_64) | Builds; its 239 tests pass, as a Switch 1 and as a Switch 2 title. |
| Windows (x64) | Builds, with a cross-build from Linux ([cmake/windows-from-linux.cmake](cmake/windows-from-linux.cmake)); most tests pass under Wine. **Not tried on a real Windows PC yet.** |
| macOS, ARM64 | Not supported. |
| Shader converter | Its own test programs give the console's results bit for bit on an AMD card and on Mesa's software driver. |
| Example program | `examples/hello`, a small Switch program, runs from start to end. |
| [Xenoblade Chronicles](https://github.com/DuIslingr/Swordfall), [2](https://github.com/DuIslingr/Skytide), [3](https://github.com/DuIslingr/Tenfold) and [X](https://github.com/DuIslingr/Whalefall) | Run on it, on an AMD card; none played through. |
| NVIDIA and Intel cards | Not tried yet. |
| Some graphics files | Still hold cases for single games; they are moving to the ports. |
| Interfaces | Can still change. |
| Known gaps | [docs/ROADMAP.md](docs/ROADMAP.md) lists what is missing, with where it can be found. |

## What you need

- **Linux:** clang 17 or later and lld, CMake 3.25 or later, Ninja, Python 3 with `capstone`, `lz4` and `pyelftools`
  ([recomp/requirements.txt](recomp/requirements.txt)), and the development files of FFmpeg, Opus, libvpx, dav1d, libvorbis,
  X11 or Wayland, and PipeWire, PulseAudio or ALSA. `tools/port/needs.sh` names what is missing.
- **Windows:** the Visual Studio Build Tools, LLVM (clang-cl), CMake, Ninja, and the libraries of [vcpkg.json](vcpkg.json).
  From Linux it can be built with [cmake/windows-from-linux.cmake](cmake/windows-from-linux.cmake), which says what it needs.
- A GPU with Vulkan 1.3. The .NET SDK if you want the shader converter.

SDL, Dear ImGui, zstd, the Vulkan headers and a few more are downloaded by the first configure.

## Getting started

1. Build it by itself, with its tests and the example:

   ```bash
   cmake --preset linux -DNXRT_FFMPEG_SYSTEM=ON && cmake --build --preset linux && ctest --preset linux
   ```

   If your Python packages are in a virtual environment, add `-DNX_PYTHON=<its python>`.
2. Copy `examples/hello` and make it your port: [docs/GETTING_STARTED.md](docs/GETTING_STARTED.md).

> A port's build contains the game's code in translated form. Never share it, nor the converted shaders: they belong to the game's owners.

## Coming from nxrt

The namespace, the headers, the settings and the format of the lifted modules are still `nxrt`'s, so a port made with one of its descendants can
usually swap its runtime folder for Meridian. What a port has to look at is in
[docs/GETTING_STARTED.md](docs/GETTING_STARTED.md#moving-a-port-from-nxrt).

## Settings

A port reads its settings from an ini file, or from the environment as `NXRT_<SECTION>_<KEY>`. Every one is listed in
[runtime/docs/CONFIG.md](runtime/docs/CONFIG.md); switches for finding faults are in [CONFIG_MORE.md](runtime/docs/CONFIG_MORE.md).

## Reporting a problem

Open an issue with the log file, your system, your graphics card and driver, and the game's name and version. **Never attach files of the
game**, or lifted code, or converted shaders.

## For developers

| Folder | What is in it |
|---|---|
| `runtime` | the abstraction layer, `nxrt` |
| `recomp` | the recompiler, `nxrecomp`, and its tests |
| `cmake/NxrtGame.cmake` | `nxrt_add_game()`, which makes a port |
| `addons` | formats of single developers |
| `tools` | the program and the packer of releases (`port`), shader converter, `.nup` unpacker, texture and tiling tools, a small Switch toolchain for test programs |
| `examples` | complete ports of test programs: `hello`, and `modules`, which loads code while it runs |

Changes need a test that fails without them where that is possible, and a line in [CREDITS.md](CREDITS.md) when they come from another project.

## Legal

Meridian is an independent project. It is not affiliated with or endorsed by Nintendo, NVIDIA or any game's developer or publisher. All
trademarks belong to their owners and are used only to say what the software works with. It does not decrypt games and needs no keys.

## License

[GPL-3.0-or-later](LICENSE). Parts under other licences are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Credits

Most of this code was written by other people. The line runs from drakolordx7's **nxrecomp** through **fefw-recomp** and weile10000's
**xc2-ns2-recomp** to leitoga's **Xenoblade ports**, where this repository's history begins. [CREDITS.md](CREDITS.md) names their authors, every
project a fix was taken from, and the tools and libraries.

Much of the work on this repository was done with an AI assistant; those commits say so.
