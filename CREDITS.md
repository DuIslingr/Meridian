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
| [Duck912/kar-ns2-recomp](https://github.com/Duck912/kar-ns2-recomp) | GPL-3.0-or-later | dbfed22, 0d7aaeb, 6f7be18: registers per fiber, order of unmapping; that a module the game loads (NRO) is put back from its own file at the address it was translated for, with the build id as the key |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX), `src/common/utilities/zbic.c` | GPL-3.0-or-later | e1ceb819b: how ZBIC writes its probability tables (here the tables are written anew for zstd) |
| [Atmosphere-NX/Atmosphere](https://github.com/Atmosphere-NX/Atmosphere) | GPL-2.0, facts only | how the console's module service checks its input, packed NRO files, the flags of program files; how the kernel (mesosphere) answers memory, thread, wait and information calls; the file service's checks and paths, `fatal:u`'s arguments; what a waiter is told when a mutex's holder is gone, requests sent without waiting, commits with a file still open |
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
| [MorpheusCode117/xc3-ns2-recomp](https://github.com/MorpheusCode117/xc3-ns2-recomp) | GPL-3.0-or-later | 30674ac9e: masked clears built for the pass's real formats |
| [drakolordx7/nxrecomp](https://github.com/drakolordx7/nxrecomp) | GPL-3.0-or-later | 4085c9a: sample count of passes without a first colour target |
| [OpenSmash-Ultimate/ssbu-recomp](https://github.com/OpenSmash-Ultimate/ssbu-recomp) | GPL-3.0-or-later | edb7f65c: order between a texture clear and what follows |
| [zortos293/Lichii](https://github.com/zortos293/Lichii) | GPL-3.0-or-later | 04a8bc894f: ClearTexture keeps to its region and channel mask |
| [drakolordx7/switch2-recomp](https://github.com/drakolordx7/switch2-recomp) | GPL-3.0-or-later | 67713f642: vertex strides set again after a pipeline of the back end's own |
| [MorpheusCode117/xc3-ns2-recomp](https://github.com/MorpheusCode117/xc3-ns2-recomp) | GPL-3.0-or-later | 30674ac9e: alpha of RGBX targets in blending |
| [didslima/PokeV-Recomp](https://github.com/didslima/PokeV-Recomp) | MIT | vertex divisors above 1 |
| [CheezerWheezer/CheezyEmu](https://github.com/CheezerWheezer/CheezyEmu) | GPL-3.0-or-later | 45d3b1b84b: comparing samplers in plain samples |
| [Revivedx/SavageWindRecomp](https://github.com/Revivedx/SavageWindRecomp) | MIT | 5c5eea3c57: the feature behind the dynamic states, for RADV |
| [xinthefreefallxai/ObeliskChamber](https://github.com/xinthefreefallxai/ObeliskChamber) | GPL-3.0-or-later | 5756970ce: no draw without its descriptor sets |
| [drakolordx7/nxrecomp](https://github.com/drakolordx7/nxrecomp) | GPL-3.0-or-later | 39a68b2: order of an occlusion report |
| [AngeloAscheri/mario-tennis-fever-recomp](https://github.com/AngeloAscheri/mario-tennis-fever-recomp) | MIT | 726b880: viewports beyond the GPU's limits (log) |
| [jaigner-hub/metroid-prime-4-recomp](https://github.com/jaigner-hub/metroid-prime-4-recomp) | MIT | 7a8cf3b7, 66ce880e: depth-stencil texels in buffers (D24S8) |
| [zortos293/Lichii](https://github.com/zortos293/Lichii) | GPL-3.0-or-later | c3375cb189: depth-stencil texels in buffers (D32S8) |
| [wharlewts/xc2-recomp](https://github.com/wharlewts/xc2-recomp) | MIT | d53cb78c53: a refused present submission no longer stops the picture |
| [adriadam10/mkw-recomp](https://github.com/adriadam10/mkw-recomp) | MIT | b2cc2e7b9: failed command buffer recordings |
| [jaigner-hub/metroid-prime-4-recomp](https://github.com/jaigner-hub/metroid-prime-4-recomp) | MIT | e6b5ba7c: pace and wording of swapchain retries |
| [xinthefreefallxai/ObeliskChamber](https://github.com/xinthefreefallxai/ObeliskChamber) | GPL-3.0-or-later | 5756970ce: saving a very large pipeline cache |
| [tangerineturtle1/NX2navi](https://github.com/tangerineturtle1/NX2navi) | all rights reserved (work after its import): facts only, nothing copied | 8dc6d0c59: Reflex timings on old NVIDIA drivers |
| [sostenesfreitas/ocarina-recomp](https://github.com/sostenesfreitas/ocarina-recomp) | GPL-3.0-or-later | da26a8726: quarantine of pipelines that crash the driver's compiler |
| [drakolordx7/switch2-recomp](https://github.com/drakolordx7/switch2-recomp) | GPL-3.0-or-later | 6918a9e05: a lost GPU reported to the game (as a setting) |
| [xinthefreefallxai/ObeliskChamber](https://github.com/xinthefreefallxai/ObeliskChamber) | GPL-3.0-or-later | a5a89cd3e, 2adc9521f: memory budget in the allocator, a nearly full small BAR heap is passed over |
| [Ivanprestef2/Monado-Reborn](https://github.com/Ivanprestef2/Monado-Reborn) | MIT | 4f6de8f911, c42ab26d4b: caches step down before video memory runs out |
| [gminustwo/primerecomp](https://github.com/gminustwo/primerecomp) | MIT | b87fa950, 0072a9bd: free, wait and retry when an image finds no video memory; textures without one are tried again |
| [valentderah/totk-pc-recomp](https://github.com/valentderah/totk-pc-recomp) | MIT | 78c482845e: alpha test as a discard in the fragment shader |
| [fedebuonco/nxrt](https://github.com/fedebuonco/nxrt) | Unlicense | b9092ee9b2 (values from nxnative, MIT): NVN version by the game's SDK; dd3a259e65: ZCull storage size is not 0 |
| [Revivedx/SavageWindRecomp](https://github.com/Revivedx/SavageWindRecomp) | MIT | 4afca846b2: the view formats of an image in a list |
| [valentderah/totk-pc-recomp](https://github.com/valentderah/totk-pc-recomp) | MIT | d8528dcaa3: the same for colour targets |
| [sostenesfreitas/ocarina-recomp](https://github.com/sostenesfreitas/ocarina-recomp) | GPL-3.0 | 297d8a87d: found that GPUs which cannot render to RGB9E5 lose those passes; solved here with another image format |
| [AngeloAscheri/mario-tennis-fever-recomp](https://github.com/AngeloAscheri/mario-tennis-fever-recomp) | MIT | 4266589 (from totk-pc-recomp and nxnative): that loops waiting on memory need care; the lifter's own search is new (nxrecomp/polls.py) |
| [valentderah/totk-pc-recomp](https://github.com/valentderah/totk-pc-recomp), by way of [Ivanprestef2/Monado-Reborn](https://github.com/Ivanprestef2/Monado-Reborn) 874d4e6e03 | MIT | recomp/flags.py: the condition flags of a lifted function in a local |
| [fedebuonco/nxrt](https://github.com/fedebuonco/nxrt) | Unlicense | c41d913a27, f82b856258: 32-bit programs recognised; exception tables in other encodings or without a header |
| [weile10000/xc2-ns2-recomp](https://github.com/weile10000/xc2-ns2-recomp) | GPL-3.0-or-later | ef897891d: held submissions go out before a present that waits or is left out |
| [Dittobyte/Crest](https://github.com/Dittobyte/Crest) | GPL-3.0 (added later): idea only | 815865fc9: the render thread sends its own batch before waiting for it |
| [kuraeow/ultratears](https://github.com/kuraeow/ultratears) | GPL-3.0-or-later | edcb13d044: game barriers that order nothing in Vulkan |
| [MorpheusCode117/xc3-ns2-recomp](https://github.com/MorpheusCode117/xc3-ns2-recomp) | GPL-3.0-or-later | 3732d6b25: storage images that are only read do not count as written |
| [BluetufieBugado/SuperMarioWonderRecomp](https://github.com/BluetufieBugado/SuperMarioWonderRecomp) | MIT | 4a992630: zeros past the end of a vertex stream |
| [CheezerWheezer/CheezyEmu](https://github.com/CheezerWheezer/CheezyEmu) | GPL-3.0-or-later | c08bd7432b: robust storage reads (as a setting) |
| [drakolordx7/switch2-recomp](https://github.com/drakolordx7/switch2-recomp) | GPL-3.0-or-later | b1f1bb3b0: small dispatches work in the pool |
| [a55uka/nup](https://github.com/a55uka/nup) | MIT | SPEC.md: the layout of .nup packages (`runtime/src/loader/nup.cpp`, `tools/unpack_nup.py`) |
| [masagrator/xc3fsr](https://github.com/masagrator/xc3fsr), [xc1fsr](https://github.com/masagrator/xc1fsr), [xc2fsr](https://github.com/masagrator/xc2fsr) | GPL-2.0: facts and ideas, no code | which parts of the Xenoblade games count frames instead of time (`addons/monolith`, and the ports) |
| [kuraeow/ultratears](https://github.com/kuraeow/ultratears) | GPL-3.0-or-later | 1da87a642d: presents on a queue of their own (as a setting) |
| [OpenSmash-Ultimate/OpenSmash-Ultimate](https://github.com/OpenSmash-Ultimate/OpenSmash-Ultimate) | GPL-3.0 | db1432ec, 4748053b: memory the game has given back reads as zeros |
| [OpenSmash-Ultimate/OpenSmash-Ultimate](https://github.com/OpenSmash-Ultimate/OpenSmash-Ultimate) | GPL-3.0 | 1792baba, 5c5043c3, d4e946eb: the pipelines at the driver are named in reports; compiles that hang or allocate without end are remembered |
| [OpenSmash-Ultimate/OpenSmash-Ultimate](https://github.com/OpenSmash-Ultimate/OpenSmash-Ultimate) | GPL-3.0 | 16d24cee: PackHalf2x16 done with integers for AMD cards (a setting here, as a SPIR-V rewrite) |
| [OpenSmash-Ultimate/OpenSmash-Ultimate](https://github.com/OpenSmash-Ultimate/OpenSmash-Ultimate) | GPL-3.0 | e25df87a: shader modules given back to the driver (idea; here the words are packed and a module exists only during a compile) |
| [OpenSmash-Ultimate/OpenSmash-Ultimate](https://github.com/OpenSmash-Ultimate/OpenSmash-Ultimate) | GPL-3.0 | cad4e42b: a missing mailbox present mode becomes fifo, not immediate |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX) | GPL-3.0-or-later | ee6e9c235: a fragment shader itself asks for early depth and stencil tests in its control section |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX) | GPL-3.0-or-later | 936f9c925: the samples-passed counter goes on after a report and needs no reset (idea; here several queries are added up on the GPU) |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX) | GPL-3.0-or-later | c0d5106c1: a counter report's timestamp is in the GPU's 614.4 MHz ticks |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX) | GPL-3.0-or-later | d77e9ee59: a uniform buffer's size is rounded up to 256 bytes, and a size of 0 unbinds it |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX) | GPL-3.0-or-later | d7c645110: up to 32 vertex attributes |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX) | GPL-3.0-or-later | f062e14f0, e6ef55269: a depth outside the range is clamped to 0..1 with the depth clamp off (here through VK_KHR_depth_clamp_zero_one) |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX) | GPL-3.0-or-later | 65ff7298c, 650240033, 7f5123580: storage sizes, alignments, classes and ZCull sizes of textures as the Switch driver answers them |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX) | GPL-3.0-or-later | c973b8fbd: a wait for a sync nothing fenced fails at once |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX) | GPL-3.0-or-later | 0aae8f941, 75b49fbec: pipelines made one at a time (here a setting) |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX) | GPL-3.0-or-later | 403be1788, e5292c05b, 524d44d1e, a37f75813, cd7e69013, 065230218: what F2IP, PSETP, the w scale factors, doubles, IMAD.WIDE.X and TXD with a uniform handle do (shader converter, written anew) |
| [scarletnx/xspe](https://github.com/scarletnx/xspe) | GPL-3.0 | shader notes and `sm53-*.lisp`: 64-bit subtraction with IADD.X, signed offsets of RED and MOV, the second value of SUATOM.CAS, offsets of TLD4.PTP, FRND.F16, the quad mask of MOV, the sums of IADD3, IMAD and LEA with a carry, INC and DEC atomics, the order of TXD's slopes (shader converter, written anew) |
| [scarletnx/uam](https://github.com/scarletnx/uam) (deko3d's shader compiler by fincs, with Mesa's Maxwell code generator) | zlib; the Mesa part MIT | what XMAD.X, ALD.O in control shaders, PIXLD.COVMASK, indexed IPA and SR_PRIM_TYPE mean (shader converter, written anew) |
| [scarletnx/deko3d](https://github.com/scarletnx/deko3d) (deko3d by fincs) | zlib | what belongs to a queue, gl_BaseVertex without indices, draws without instances (facts) |
| [scarletnx/ucas](https://github.com/scarletnx/ucas) | GPL-3.0-or-later | `tests/f16.ucas`: an integer becomes a half with one rounding; the low bits of BC7 mode 6 (facts) |
| [cobesz/Xenoblade3-Switch2-Port](https://github.com/cobesz/Xenoblade3-Switch2-Port) | GPL-3.0 | 74f70452: vertex formats of three small components in two parts |
| [LittleHeadchii/Xenoblade3-Switch2-Port](https://github.com/LittleHeadchii/Xenoblade3-Switch2-Port) | GPL-3.0 | 1c63b2b2, 834026ac: no pipeline libraries on AMD's own Windows driver |
| [xinthefreefallxai/ObeliskChamber](https://github.com/xinthefreefallxai/ObeliskChamber) | GPL-3.0-or-later | cdb03b2a, 41b4a2cb: a dropped submission leaves no texture half uploaded; 45d99e14: the start of a film is no loading screen |
| nxnative (fork of hatsunemiku3901831) | MIT | 9e49dfeb2: the output that ends a film has the last picture's time |
| [zortos293/Lichii](https://github.com/zortos293/Lichii) | GPL-3.0-or-later | 84a8aea2b2, 45e4cfb18d: Stop lets a film's fences go; 0b2fdacaa2: the built-in fonts as a set, Switch 2's web page applet; the frame history Unreal waits for; a console without a camera; the size of the DLSS object per driver |
| [Eden](https://git.eden-emu.dev/eden-emu/eden) | GPL-3.0-or-later | 00a1c392e: 24 Opus decoders and the results for one more; 3b81d2e33: a picture is read in its own size; 07f40d5ca: the focus comes back after an applet; the layout of SaveDataCreationInfo2 |
| [Ryubing](https://github.com/Ryubing) | MIT | a16a0721: the commands for play reports by firmware |
| [scarletnx/xspe](https://github.com/scarletnx/xspe) | GPL-3.0 | the styles of Joy-Con 2, saves made and read the newer ways, a network scan that ends, small floats flushed to zero by the driver |
| swsh-recomp and Solistia (forks) | MIT | c209740e91, bd45c062f6: DT_INIT, DT_FINI and IFUNC resolvers are functions of a module (idea) |
| [scarletnx/amberlith](https://github.com/scarletnx/amberlith) | GPL-3.0 | `source/tests/t_nvn.c`, `ounce/t_nvn2.c`: what NVN's builders, getters, states and copies answer and do on a console (facts; its test program runs on Meridian) |
| [Dittobyte/Crest](https://github.com/Dittobyte/Crest) | GPL-3.0 (added later): idea only | fd585626b: integers become floats in the instruction's rounding (shader converter) |
| [zortos293/Lichii](https://github.com/zortos293/Lichii) | GPL-3.0-or-later | 548a3663e0: MEMBAR.CTA outside a compute shader (shader converter) |
| [peiikai/LASRecomp](https://github.com/peiikai/LASRecomp) | MIT | f88df7be0: a thread that only yields sleeps a little at each yield (as a setting) |
| [OpenSmash-Ultimate/OpenSmash-Ultimate](https://github.com/OpenSmash-Ultimate/OpenSmash-Ultimate) | GPL-3.0 | b3153473: the floating-point mode of game threads put back when host code changed it |
| [scarletnx/amberlith](https://github.com/scarletnx/amberlith) | GPL-3.0 | docs/cases.tsv: a wait on a handle that cannot be waited on answers InvalidHandle |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX) | GPL-3.0-or-later | 9fb4d842a, b06555076: the output of a web page that was closed |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX) | GPL-3.0-or-later | c9dddf655, 6d56d8c35, d1d517dac, 77dd78230, 08601a04b, 4f79b18a2: transfer storages, stored open contexts, acc:u1, the movie maker, key code maps and small commands |
| [sostenesfreitas/ocarina-recomp](https://github.com/sostenesfreitas/ocarina-recomp) | GPL-3.0 | 1e41f464c: a settings file that may come from somebody else cannot name a library to load |
| [OpenSmash-Ultimate/OpenSmash-Ultimate](https://github.com/OpenSmash-Ultimate/OpenSmash-Ultimate) | GPL-3.0 | a823c7b9, dd07d8b5: sound goes on after the output device was unplugged |
| [OpenSmash-Ultimate/OpenSmash-Ultimate](https://github.com/OpenSmash-Ultimate/OpenSmash-Ultimate) | GPL-3.0 | a002612e: the game hears of the window's focus (idea; as a setting) |
| [OpenSmash-Ultimate/OpenSmash-Ultimate](https://github.com/OpenSmash-Ultimate/OpenSmash-Ultimate) | GPL-3.0 | 18fe4256, b3c92714: the guest memory map and its last changes in the crash report (idea) |
| [tangerineturtle1/NX2navi](https://github.com/tangerineturtle1/NX2navi) | all rights reserved (work after its import): facts only, nothing copied | 13eb24e0a, 43a06b9fe, ef59ca18b, 8a65cef7b: sent signals, driver messages and the write tracking method in the log (idea) |
| [drakolordx7/nxrecomp](https://github.com/drakolordx7/nxrecomp) | GPL-3.0 | cfb0710: a save commit and a save's .meta survive a power cut (idea) |
| [OpenSmash-Ultimate/ssbu-recomp](https://github.com/OpenSmash-Ultimate/ssbu-recomp) | GPL-3.0 | 31cc0b08: files and folders of a dump and of mods are found in any upper and lower case on Linux (idea) |
| [OpenSmash-Ultimate/OpenSmash-Ultimate](https://github.com/OpenSmash-Ultimate/OpenSmash-Ultimate) | GPL-3.0 | ea045cfa: the launcher says why a game ended badly (idea) |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX) | GPL-3.0-or-later | 9a4e31d16, c46c8b1b0, 065c0981a: streamed storage reads take a console's time (idea; as a setting) |
| [K0NL/B2recomp](https://github.com/K0NL/B2recomp) | GPL-3.0 | 9acfba44: found that RADV cannot blit into combined depth-stencil images; solved here with a compute shader |
| [trzz1214/RenHDrum](https://github.com/trzz1214/RenHDrum) | MIT or Apache-2.0 | what the Switch 2 rumble command 214 carries and how strong it has to feel (parts of it from Ryujinx, MIT) |
| [peiikai/ReTri](https://github.com/peiikai/ReTri) | MIT | d5ddfb6ed1: sound frames at a steady pace |
| [Malachiwisdom/AnkaNative](https://github.com/Malachiwisdom/AnkaNative) | MIT | the same, steered by the output queue |
| [eliasm4r/AgeOfCalamityRecomp](https://github.com/eliasm4r/AgeOfCalamityRecomp) | GPL-3.0 | 54d8b21a: a limiter for mixes over full scale |
| [yozander2009-stack/Metroid-Dread-Recomp](https://github.com/yozander2009-stack/Metroid-Dread-Recomp) | Apache-2.0 (SwitchRecomp by MZ Labs) | 3f99e4b6: large heap blocks given back to the system (idea; as a setting, off) |
| [valentderah/totk-pc-recomp](https://github.com/valentderah/totk-pc-recomp) | MIT | 87a71e3a0d: a thread of its own for the controllers |
| [AksharDP/xc2-recomp](https://github.com/AksharDP/xc2-recomp) | MIT | c00bc8f2bd: old FSR images live until the commands that use them are done |
| [pixl27/ProjectReLink](https://github.com/pixl27/ProjectReLink) | GPL-3.0 | 9fc9a8317d: which draws must not be left out while their shader compiles |
| [HanYolo1/timeLink](https://github.com/HanYolo1/timeLink) | GPL-3.0 | c0ad309190: the same for the pieces of an atlas |
| [weile10000/xc2-ns2-recomp](https://github.com/weile10000/xc2-ns2-recomp) | GPL-3.0-or-later | ec8b1ada9: a texture that moved keeps its image |
| [adriadam10/mkw-recomp](https://github.com/adriadam10/mkw-recomp) | MIT | 060c0c67e: a texture written with the same bytes is not uploaded |
| [LMWorks/CradleKit](https://github.com/LMWorks/CradleKit) | GPL-3.0 | e3699eb2: GPU results put back word by word against a picture from before |
| [LuvAbyss/B3-Express](https://github.com/LuvAbyss/B3-Express) | GPL-3.0 | 8309e6fe: the same |
| [Puddz/Aionios-Native](https://github.com/Puddz/Aionios-Native) | GPL-3.0-or-later | 017c23865: pool copies that nothing uses go back when video memory is short; 5fdc0aae3: the dots of Xenoblade 2 at the real pixel size |
| [ElKiro1311/smrpg-recompiled](https://github.com/ElKiro1311/smrpg-recompiled) | MIT | 56a16106da: discarded pixels go on as helpers for their neighbours |
| [Zexyen/Affogato](https://github.com/Zexyen/Affogato) | GPL-3.0 | 7ec2ec37cc: the same |
| [seedds/nxnative](https://github.com/seedds/nxnative) | MIT | 1ac400bc: early tests in shaders that cut pixels out; the control flow, dead code and depth register fixes of `tools/shader-converter/harness/translator`, exact sines, SETP with its own predicate, LEA.HI.SX32; e110976e: a vertex shader waits for the draws that read what it writes over; b9be94f7: new threads take over the floating-point mode; d1ef5d7b, 51438884, 8e06d235: samplers and stencil reads; 9215a6dd, 60730379: Monolith's memory regions use their mutex |
| [Dittobyte/Recompia](https://github.com/Dittobyte/Recompia) | GPL-3.0-or-later | f0d10596, 210f32d8: a save with a part missing is not committed, Vulkan without broken layers; shared named locks, signal stacks, causes of failed reads and writes (ideas) |
| [Dittobyte/Crest](https://github.com/Dittobyte/Crest) | GPL-3.0 | `diag/config.cpp`, `diag/log.cpp` and others: an unreadable settings file is not written back, a program file of another version is named; shared locks; numbers in sound updates that lie outside the tables (ideas) |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX) | GPL-3.0-or-later | `runtime/loader.c`, `fs.c`, `kernel/sync`, `docs/memory-accounting.md`, `gpu/nvn`: result numbers, the console's data archives and stand-ins for them, signals and memory sums, vertex stage, transform feedback, sample masks, compute limits, the NVN versions of the SDKs (facts and ideas, written anew) |
| [shikosu/xc2-ns2-recomp-linux](https://github.com/shikosu/xc2-ns2-recomp-linux) | GPL-3.0-or-later | c220978: size of fiber stacks, frame pointers (ideas) |
| [Puddz/Aionios-Native](https://github.com/Puddz/Aionios-Native) | GPL-3.0-or-later | storage buffers with bounds on Windows (idea, their measurements) |
| [Duck912/kar-ns2-recomp](https://github.com/Duck912/kar-ns2-recomp) | GPL-3.0-or-later | dbfed22, 0d7aaeb, 0442d7c: the SDK's record of the current fiber; e671eb1: a film pool with one image per buffer |
| [xinthefreefallxai/ObeliskChamber](https://github.com/xinthefreefallxai/ObeliskChamber) | GPL-3.0-or-later | dcca1bb0, 216d0f8f: replaced sound effects live until the frame that uses them is done, pace without a sound device (ideas) |
| [zortos293/Lichii](https://github.com/zortos293/Lichii) | GPL-3.0-or-later | 5831a5fc8d: the versioned Opus decoder session of Switch 2 (`services/hwopus_session.cpp`, adapted); 1842e9f5f6: the encoding of a keyboard check; fd4e5a855c, 32ba5b4a2e: the remote memory region and its size |
| [zortos293/Lichii](https://github.com/zortos293/Lichii) | GPL-3.0-or-later | 38337aa388: a new thread that matters more reads its arguments before its creator goes on; b4ce42da96: virtual pool pages mapped over others; 047de9468d: depths rounded as 24 bits hold them; 40aa593b07: skies stay on the far plane; targets that newer ones cover are given back |
| [zortos293/Lichii](https://github.com/zortos293/Lichii) | GPL-3.0-or-later | 5f4d19d2a4, 6e289d8935, 04593ac9a6: buffers and images through a game's own uniform blocks, texture queries with a uniform handle; the table of separate texture and sampler handles |
| [Eden](https://git.eden-emu.dev/eden-emu/eden) | GPL-3.0-or-later | `sfdnsres.cpp` (adapted): names that need no network and the console's error numbers; view formats of an image, sharing in the buffer cache (ideas) |
| [Ryubing](https://github.com/Ryubing) | MIT | images that are only written, clears of single layers, memory brought up to date before a present, alignment of storage buffers |
| [scarletnx/ScarletNX](https://github.com/scarletnx/ScarletNX) | GPL-3.0-or-later | the surface record of a texture, separate handle values, where Switch 1 shaders keep their tessellation settings; `sm86.sail`: matrix, atomic and sleep instructions (shader converter, written anew) |
| Forks of ScarletNX and Lichii by Slopinator99 and djipi71 | GPL-3.0-or-later | 44e6095cad64: pages are touched before the driver imports them; fb5ee9251b, b2f42ff42b: storage addresses in uniform blocks (facts) |
| [seedds/nxnative](https://github.com/seedds/nxnative) | MIT | 62f70c77: buffers that shaders order themselves are coherent |
| [scarletnx/xspe](https://github.com/scarletnx/xspe) | GPL-3.0 | measured costs of submissions and clears on AMD handhelds (facts) |
| [scarletnx/amberlith](https://github.com/scarletnx/amberlith) | GPL-3.0 | its socket cases: what loopback sockets answer (facts) |
| [sinedgiveaways/mkw-remote-together](https://github.com/sinedgiveaways/mkw-remote-together) | MIT | 3e48ac0f: sparse pages that move; 12ff1f82, 0ed965e5: thread stacks on Windows grow by hand (ideas) |
| swsh-recomp (fork) | MIT | 33fb92a7a4: setjmp treated like an exception (idea) |
| [OpenSmash-Ultimate/OpenSmash-Ultimate](https://github.com/OpenSmash-Ultimate/OpenSmash-Ultimate) and its forks by hype-bros and kirby1997 | GPL-3.0 | 30674939, 84e6c0d4: freed video memory and fiber stacks; 60f3b137, 9664294d, 1970b594, 6a98439c, 5381599b: a save commit that fails keeps its files to itself (ideas) |
| [pixl27/ProjectReLink](https://github.com/pixl27/ProjectReLink), fork of lokodoshape | GPL-3.0 | 409ac703: shader preparation minds free memory (idea) |
| [Revivedx/SavageWindRecomp](https://github.com/Revivedx/SavageWindRecomp) (fork) | MIT | da55731240: sharing of imported memory on amdgpu |
| [jmars125/xc3-recomp](https://github.com/jmars125/xc3-recomp), fork of dan4astr | MIT | 6a96ad96f: numbers are finished before they become halves |
| [LittleHeadchii/Xenoblade3-Switch2-Port](https://github.com/LittleHeadchii/Xenoblade3-Switch2-Port) | GPL-3.0 | quad shuffles on Intel |
| [DXVK](https://github.com/doitsujin/dxvk) | zlib | 74efc5e4, 56bac6b1: sines and cosines on Intel; border colours of swizzled views; memory budgets, second blend sources |
| [Mesa](https://gitlab.freedesktop.org/mesa/mesa) | MIT | NAK, NVK, nil and RADV: encodings and meaning of shader instructions, block depth of 3D textures, provoking vertex, invariant positions, known driver faults (facts) |
| [Dolphin](https://github.com/dolphin-emu/dolphin) | GPL-2.0-or-later | driver faults and depth clamping (facts) |
| [Cemu](https://github.com/cemu-project/Cemu) | MPL-2.0 | pipelines tried again after memory ran out, a limit on samplers, clears that drivers get wrong (ideas) |
| [Xenia](https://github.com/xenia-project/xenia) | BSD | issue 756: 24-bit depth on AMD cards (idea) |
| [RPCS3](https://github.com/RPCS3/rpcs3) | GPL-2.0: ideas only, no code | driver faults, minimised windows, border colours |
| Skyline and Strato | facts only, no code | answers of btm:u and bt, one image in two slots, depth bounds, the smallest level range |
| yuzu's SDL driver | GPL-2.0-or-later | which axes of a pad's motion sensors are which on the console (facts) |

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
