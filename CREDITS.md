# Credits

Most of this runtime was written by other people. The git history here begins with the first public commit of leitoga's Xenoblade Chronicles 3
port and keeps the authors of everything since. **Work from before that, and work taken over from other projects in single commits, came
without its own history. This file names where it came from.** Licence texts and notices are in `licenses/`, `THIRD_PARTY_NOTICES.md` and
`runtime/THIRD_PARTY_NOTICES.md`; the commit that brought a fix also names its source.

People are listed by the names in the projects' own git logs, most commits first, and the lists are cut short: the projects' histories have all of
them. If you are missing or want to be named differently, please open an issue.

## Where the code comes from

### nxrecomp: the origin

[drakolordx7/nxrecomp](https://github.com/drakolordx7/nxrecomp) (before: drakolordx7/MetroidPrimeRemasteredRecomp), GPL-3.0

`nxrt`, the runtime, and `nxrecomp`, the recompiler, were written here for Metroid Prime Remastered. The first commit with `nxrt` is d4d6ac6 of
2026-10-21, the oldest public one known to us. The game boundary (`runtime/docs/GAME_BOUNDARY.md`) comes from here too.

Authors: drako, w2c, hifps

### smo-recomp

[Coz-0/smo-recomp](https://github.com/Coz-0/smo-recomp) (Super Mario Odyssey), GPL-3.0-or-later

The recompiler grew out of its lifter (f88beab), and parts of the runtime follow its patterns; `runtime/README.md` names them file by file.

### Super Mario Bros. Wonder port

BelmanteGu/SuperMarioWonderRecomp (copy: [BluetufieBugado/SuperMarioWonderRecomp](https://github.com/BluetufieBugado/SuperMarioWonderRecomp)), MIT

The NVN shader and SPIR-V patch code, and patterns for the kernel and the loader (`runtime/README.md`, file by file); notice in `runtime/THIRD_PARTY_NOTICES.md`.

Authors: BelmanteGu

### fefw-recomp

[metrist38/fefw-recomp](https://github.com/metrist38/fefw-recomp) (first published as Goldoire/fefw-recomp, since removed), GPL-3.0-or-later

The Switch 2 side of the runtime, and the form in which the runtime, the recompiler and the texture and tiling tools reached this repository. Later fixes ported singly: 02ed84a, 6bea9fd, fc968ee, 45c9c80, 19f219b, 86a968c, 684660b, 83538ad.

Authors: metrist38, Stephen Jayakar, moistman7, Goldoire, Paulius, Stellarznith, XiØN, Abubakar-ux, Agenlone1y2016, Aidan Kinzett, faisalkindi, Armored Wheels, Zacharias Xenakis, itaskaev2, ranbinrang-rgb, wakakak549

### xc2-ns2-recomp

[weile10000/xc2-ns2-recomp](https://github.com/weile10000/xc2-ns2-recomp), GPL-3.0-or-later

The Switch 2 line of the runtime. leitoga took it at 7a6fbd8 (2026-11-25); 266 later commits, up to 2026-12-22, were merged in one step.

Authors: weile10000, xc2-recomp, nikolaybutnik, UrsineBear, Revelans, gettbitgirl, MoFan13, ItsPoofy, xc2-agent, hansnmor, xc2-contributor, Dokman, Sergi Canaleta Fondó, jacobswin, weile

### Linux and Windows ports of the Xenoblade games

[leitoga/XC3-PC-PORT](https://github.com/leitoga/XC3-PC-PORT) (also XC1, XC2, XCX), GPL-3.0-or-later

The native Linux runtime. **History kept here** from its first public commit.

Authors: leitoga

## Fixes taken from related projects

| project | licence | what (commits of that project) |
|---|---|---|
| [shikosu/xc2-ns2-recomp-linux](https://github.com/shikosu/xc2-ns2-recomp-linux) | GPL-3.0-or-later | 5faa797, 9863655, 861e7d9, dce6c8a, c220978: pipeline key saving, hidden Wayland windows, fibers across threads, exit order |
| Franmarr/xc2-ns2-recomp-cpu-optimization (no longer public) | GPL-3.0-or-later | f7bddea: less locking and counting on the hot paths |
| [TwistTsai/xc2-ns2-recomp](https://github.com/TwistTsai/xc2-ns2-recomp) | GPL-3.0-or-later | f560046: memory type of imported pools |
| [Puddz/Aionios-Native](https://github.com/Puddz/Aionios-Native) | GPL-3.0-or-later | 7d46b6b, cb345c3, d9691b7, e0f8cc6, 03770c8, 78b1b4f, 9f4810e, fca474c, 795c156, 1f89614, efe036d, b8a2079: shader precision on AMD, pipelines, stream-out, descriptor sets, faster translated code, films |
| [xinthefreefallxai/ObeliskChamber](https://github.com/xinthefreefallxai/ObeliskChamber) | GPL-3.0-or-later | 831d1064, 13ef9a3a, cb7ffd92, 6952e368, 8ab7224a, 70372f97, 5756970c, 1fc097ce: failed writes, kernel events, texture lifetime, shader reflection, open game files, waiting for memory, short waits |
| [XiONDiGiTaL/EmblemWeave](https://github.com/XiONDiGiTaL/EmblemWeave) | GPL-3.0-or-later | b37b5024, 876e53e0, 92b6d769, 671d84c2, 2bb114ef, d9c2813b, 5e654ade: pipeline cache writes, sound pacing, partial blocks |
| [Dittobyte/Recompia](https://github.com/Dittobyte/Recompia) | GPL-3.0-or-later | b1d4b6d3, b4da4b9b, c8ffeaa7, 8588ea8b, 2240cbc5: Linux locks and timers, freed GPU objects (the lock follows musl, MIT) |
| [oakosb/xc3-ns2-recomp](https://github.com/oakosb/xc3-ns2-recomp) | GPL-3.0-or-later | ac4b345, a0eaef3: memory guard, 3D render targets |
| [MorpheusCode117/xc3-ns2-recomp](https://github.com/MorpheusCode117/xc3-ns2-recomp) | GPL-3.0-or-later | f6c26fd by KazimeirzOdnowiciel: GPU copies allocated ahead |
| [Cybermoon14/xc3-ns2-recomp](https://github.com/Cybermoon14/xc3-ns2-recomp) | GPL-3.0-or-later | d416a99: freed GPU objects |
| [Lucas-blip-png/dkb-pc-recomp](https://github.com/Lucas-blip-png/dkb-pc-recomp) | MIT | unwritten pixel shader outputs |
| [AksharDP/xc2-recomp](https://github.com/AksharDP/xc2-recomp) | MIT | the idea of unpacking zlib data on the host |
| [valentderah/totk-pc-recomp](https://github.com/valentderah/totk-pc-recomp) | MIT | bc9cbbf: fewer wake-ups on a crowded Linux lock; more in `THIRD_PARTY_NOTICES.md` |
| [Duck912/kar-ns2-recomp](https://github.com/Duck912/kar-ns2-recomp) | GPL-3.0-or-later | dbfed22, 0d7aaeb, 6f7be18: registers per fiber, order of unmapping |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX), later commits | GPL-3.0-or-later | 28da5d8, 37010b1, f9f7619, 6795521, fae2c67, 4aadca9, 1657fde, 606fc0f, 3a8dd86, 7170a17, 17383e5, 21cfa34: Opus buffer sizes, bad pointers, 64-bit waits, dock and vibration, service answers (the base of many services, see `runtime/README.md`) |
| [gminustwo/primerecomp](https://github.com/gminustwo/primerecomp) | MIT | ea484c9: sound filters that can be swapped while they play |
| [fedebuonco/nxrt](https://github.com/fedebuonco/nxrt) | Unlicense | 0668211: default Miis from the game's own SDK |
| [kuraeow/ultratears](https://github.com/kuraeow/ultratears) | GPL-3.0-or-later | cd0b9c4: flushed sound buffers that were never sent |
| [drakolordx7/nxrecomp](https://github.com/drakolordx7/nxrecomp), later commits | GPL-3.0-or-later | c06e6b0, cfb0710: sound buffer offset, saves that survive a power cut |
| [Buguinha0202/SuperstarsRecomp](https://github.com/Buguinha0202/SuperstarsRecomp) | MIT | b27d46a: a random seed per process |
| [wharlewts/xc2-recomp](https://github.com/wharlewts/xc2-recomp) | MIT | 26b5abc, 89ffd77: a zero page behind modules, names Windows refuses |
| [OpenSmash-Ultimate](https://github.com/OpenSmash-Ultimate/OpenSmash-Ultimate) and its [ssbu-recomp](https://github.com/OpenSmash-Ultimate/ssbu-recomp) | GPL-3.0-or-later | da35436, 8d993a1, 6698433, 37b743e, a823c7b, ab5fe66: busy files on Windows, sleep against freeze reports, keyboard diagonals, sound devices that appear later, log lines before a crash |
| [AngeloAscheri/mario-tennis-fever-recomp](https://github.com/AngeloAscheri/mario-tennis-fever-recomp), [jaigner-hub/metroid-prime-4-recomp](https://github.com/jaigner-hub/metroid-prime-4-recomp) | MIT | ec9b65f; 50b616b: mapped memory stays readable for the graphics driver |
| [peiikai/LASRecomp](https://github.com/peiikai/LASRecomp) | MIT | 7411468: threads pause at their system calls |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX), instruction tests | GPL-3.0-or-later | `recomp/tests/a64_ported_cases.h` and the checks of `a64_cases.cpp` |
| [Revivedx/SavageWindRecomp](https://github.com/Revivedx/SavageWindRecomp) | MIT | rounding and flushing of the guest set on the host |
| [featureJosh/pokopia-recomp](https://github.com/featureJosh/pokopia-recomp), later commits | GPL-3.0-or-later | cfeae4c, 11bf157, 3fe4019: dot products, `ret` through another register |
| [kuraeow/ultratears](https://github.com/kuraeow/ultratears), exclusive monitor | GPL-3.0-or-later | 03bced5 |
| [MorpheusCode117/xc3-ns2-recomp](https://github.com/MorpheusCode117/xc3-ns2-recomp), code caves | GPL-3.0-or-later | a741325 by KazimeirzOdnowiciel |
| [seedds/nxnative](https://github.com/seedds/nxnative) | MIT | Opus handling, used by the Xenoblade game modules |

## Ideas, without code

- mkw-recomp: a refused submission is tried again
- dkb-pc-recomp: results equal to what a page holds are not written back
- UNBURGER Xenoblade Recomp Launcher: depth-only draws wait for their pipeline

## Tools and libraries

- Shader converter (`tools/shader-converter`): the shader translator of Ryujinx, continued by Ryubing (MIT); decode rules worked out from
  Mesa's NAK compiler (MIT). `tools/shader-converter/README.md` lists what differs from the original.
- `runtime/src/core/zlib_fast.cpp`: altered from `inffast.c` of zlib by Mark Adler and Jean-loup Gailly (zlib licence).
- `nvn.h`: h1k421, by way of mp1r-practice-mod (MIT).
- AMD FidelityFX (MIT), NVIDIA Image Scaling and Streamline headers (MIT), ffnvcodec headers (MIT), astcenc by Arm (Apache-2.0), bc7e and
  bc7enc_rdo by Rich Geldreich / Binomial (Apache-2.0 and others, see `tools/textures/THIRD_PARTY.md`).
- Fetched when building: SDL, volk, Vulkan-Headers, VulkanMemoryAllocator, Dear ImGui, zstd. From the system or vcpkg: libvpx, dav1d, libvorbis,
  Opus, FFmpeg.

## AI assistance

Commits written with an AI assistant carry a `Co-Authored-By` line.
