# Releases for RecompLauncher

[RecompLauncher](https://recomplauncher.com) installs a port from its GitHub releases, asks the player for their copy of the game and starts it.
A port made with Meridian may not contain the game's program, not even translated, so its release holds the port's own files and builds the game
on the player's computer the first time. `tools/port` does this for any port that has these files:

| File of the port | What is in it |
|---|---|
| `<port>` | the program players start, a few lines that source `meridian/tools/port/program.sh` |
| `game.sh` | `GAME` (the program is `build/boot/<GAME>_boot`), `TITLE`, `VERSION_TEXT`, `BUILD_ID` of the game's `main`, `MODULES`; `NEEDS_ADDON`, the title id of add-on data the game cannot start without |
| `build.sh` | builds from `dump/exefs` and `dump/romfs` into `build/` and `run/shader_cache/`, and prints a line `== ...` before each step |
| `play.sh` | starts the built program |
| `defaults/*.ini` | the settings a new install starts with; copied to `run/` once |
| `recomplauncher.json` | tells the launcher all this; [its guide](https://github.com/elripalda/RecompLauncher/blob/main/docs/DEVELOPERS.md) explains the entries |

The four Xenoblade ports ([Tenfold](https://github.com/DuIslingr/Tenfold) is one) are complete examples.

## What the program does

    ./<port>                                  plays
    ./<port> --prepare --game=<game.nup>      builds; a folder with exefs/ and romfs/ works too
    ./<port> --prepare                        builds again from the copy it has

- It names every tool and library that is missing before the long work starts (`tools/port/needs.sh`).
- It prints `progress <0-1> <text>` lines, and `wrong-input game <reason>` for a file that is not the right game.
- When nothing changed it says `progress 1 Already built`. After an update only what changed is built.
- A run that was stopped goes on where it was.

With `RECOMPLAUNCHER_DATA` set, all it makes goes into that folder: `dump`, `build` and `run` beside the program are links into it. A `.nup` is
unpacked there, and the player can then delete the original; a folder is used where it is.

## Making a release

`meridian/tools/port/package.sh 1.2.0`, in the port's folder, writes `release/<port>-1.2.0-linux-x86_64.tar.xz`. It takes only files git knows, and adds:

- Meridian, without its tests and examples;
- the finished shader converter, so that players need no .NET SDK;
- the third-party sources and Python packages a build would download.

Players still need clang, lld, CMake, Ninja, Python and the development files of FFmpeg, Opus, libvpx, dav1d, libvorbis and the window system.
The converter needs a system as new as the one it was built on, so build releases on an old one: the ports' `.github/workflows/release.yml` does
it on Ubuntu 22.04 for every tag `v1.2.0`, and leaves the release as a draft.
