# Provenance

Every source or header file that names an upstream project in its comments is listed below. The licence column gives the licence of the named upstream project. "Pattern", "idea", "structure" and "adapted" are the words the file headers use.

| File | Source (repository, file, use) | Source licence |
|---|---|---|
| `include/nxrt/diag.h` | smo-recomp `runtime/core/hostrt.c` (crash_filter), `docs/debugging.md` (ideas); SuperMarioWonderRecomp `runtime/src/kernel_watch.cpp`, `runtime/src/hle_fs.cpp` (ideas); ssbu-recomp `tests/DEBUG_MODE.md` (idea) | GPL-3.0; MIT; GPL-3.0 |
| `include/nxrt/dispatch.h` | smo-recomp `runtime/core/hostrt.c` (pattern); SuperMarioWonderRecomp `runtime/src/loader.cpp` (pattern) | GPL-3.0; MIT |
| `include/nxrt/ipc.h` | SuperMarioWonderRecomp `runtime/src/ipc.h`, `runtime/src/ipc.cpp` (structure); ScarletNX service registry (idea, no file named) | MIT; GPL-3.0-or-later |
| `include/nxrt/kernel.h` | SuperMarioWonderRecomp `runtime/src/kernel.cpp`, `runtime/src/kernel_state.h` (pattern); smo-recomp `runtime/os/os_threads.c` (pattern) | MIT; GPL-3.0 |
| `include/nxrt/memory.h` | smo-recomp `runtime/core/hostrt.c`, `runtime/os/smo_nn.c` (pattern); SuperMarioWonderRecomp `runtime/src/memory.cpp` (pattern) | GPL-3.0; MIT |
| `include/nxrt/module.h` | smo-recomp `runtime/core/hostrt.c` runtime_init (pattern); SuperMarioWonderRecomp `runtime/src/loader.cpp` (pattern) | GPL-3.0; MIT |
| `include/nxrt/svc.h` | SuperMarioWonderRecomp `runtime/src/kernel.cpp` svc_impl (pattern); smo-recomp unknown-import reporting (idea, no file named) | MIT; GPL-3.0 |
| `src/core/abi_glue.cpp` | smo-recomp `runtime/core/hostrt.c` (pattern) | GPL-3.0 |
| `src/core/hooks.cpp`, `include/nxrt/hooks.h` | ssbu-recomp `tools/lifter/relift_sites.py` (the site-list scheme the lifter follows; no code used) | GPL-3.0 |
| `src/core/nxmodule.cpp`, `include/nxrt/nxmodule.h` | smo-recomp `runtime/core/hostrt.c` (module tables registered at start-up, imports bound by name: pattern) | GPL-3.0 |
| `src/eh/catch_call.cpp`, `src/eh/unwind.cpp`, `include/nxrt/eh.h` | recomp `oracle/e2e/rt/eh_rt.cpp` (S1, table walk and landing protocol: reworked and extended); ssbu-recomp `nro_catch_call` (name and idea only); Itanium C++ ABI and LLVM libc++abi `cxa_exception.h`, `cxa_personality.cpp` (header layout and two-phase behaviour: read, not copied); ssbu-recomp `runtime/eh_runtime.h` (facts only: the SDK's older `__cxa_exception` layout, no handler means terminate without unwinding) | GPL-3.0-or-later; GPL-3.0; Apache-2.0 with LLVM exception |
| `src/eh/typeinfo.cpp` | LLVM libc++abi `private_typeinfo.cpp` (can_catch, has_unambiguous_public_base, process_found_base_class: behaviour followed, code reimplemented over guest memory); ssbu-recomp `runtime/nncxxrt.c` (facts only: the non-unique-name bit 63 of SDK typeinfos) | Apache-2.0 with LLVM exception; GPL-3.0 |
| `tests/lift/guest/rt2.h` | LLVM libc++abi `cxa_exception.cpp` (handlerCount protocol of __cxa_begin_catch / end_catch / rethrow: behaviour followed, reimplemented freestanding) | Apache-2.0 with LLVM exception |
| `tests/tools/guest_build.py`, `tests/tools/unicorn_expect.py` | import recomp `oracle/e2e/build_prog.py` and `unicorn_side.py` at build time (S1; not copied) | GPL-3.0-or-later |
| `src/core/dispatch.cpp` | smo-recomp `runtime/core/hostrt.c` (pattern); SuperMarioWonderRecomp `runtime/src/loader.cpp` (pattern) | GPL-3.0; MIT |
| `src/diag/crash.cpp` | smo-recomp `runtime/core/hostrt.c` crash_filter (idea; written from scratch) | GPL-3.0 |
| `src/diag/memguard.cpp` | SuperMarioWonderRecomp `runtime/src/memguard_win.cpp` (adapted) | MIT |
| `src/diag/stackwalk.cpp` | smo-recomp `runtime/core/hostrt.c` crash_filter (pattern) | GPL-3.0 |
| `src/diag/watchdog.cpp` | SuperMarioWonderRecomp `runtime/src/kernel_watch.cpp` (idea adapted) | MIT |
| `src/ipc/ipc.cpp` | SuperMarioWonderRecomp `runtime/src/ipc.cpp` (structure adapted) | MIT |
| `src/ipc/sm.cpp` | SuperMarioWonderRecomp `runtime/src/ipc.cpp` (structure adapted) | MIT |
| `src/kernel/handles.cpp` | SuperMarioWonderRecomp `runtime/src/kernel.cpp` handle_add, handle_get, handle_close (pattern) | MIT |
| `src/kernel/kernel_sync.cpp` | SuperMarioWonderRecomp `runtime/src/kernel.cpp` (logic ported, reworked) | MIT |
| `src/kernel/sched.cpp` | smo-recomp `runtime/os/os_threads.c` (measurement cited, no code named) | GPL-3.0 |
| `src/kernel/svc.cpp` | SuperMarioWonderRecomp `runtime/src/kernel.cpp` svc_impl (dispatch pattern) | MIT |
| `src/kernel/svc_info.cpp` | SuperMarioWonderRecomp `runtime/src/svc_process.cpp` (semantics adapted) | MIT |
| `src/kernel/svc_memory.cpp` | SuperMarioWonderRecomp `runtime/src/kernel.cpp`, `runtime/src/svc_process.cpp` (semantics adapted) | MIT |
| `src/kernel/svc_thread.cpp` | SuperMarioWonderRecomp `runtime/src/kernel.cpp` svc_impl (structure adapted) | MIT |
| `src/kernel/thread.cpp` | SuperMarioWonderRecomp `runtime/src/kernel.cpp` new_thread, thread_main (pattern); smo-recomp `runtime/os/os_threads.c` (pattern) | MIT; GPL-3.0 |
| `src/kernel/time.cpp` | smo-recomp `runtime/os/os_threads.c` sleep_ns (pattern); SuperMarioWonderRecomp `runtime/src/kernel.cpp` system_tick (pattern) | GPL-3.0; MIT |
| `src/loader/nso.cpp` | Switchbrew NSO page (header layout, segment table, MOD0 at text +4) and the LZ4 block format description (lz4/lz4 doc/lz4_Block_format.md); both are file-format facts, the code is written from scratch | n/a |
| `src/loader/module.cpp` | smo-recomp `runtime/core/hostrt.c` runtime_init (pattern); SuperMarioWonderRecomp `runtime/src/loader.cpp` (pattern) | GPL-3.0; MIT |
| `src/mem/memory.cpp` | smo-recomp SetMemoryHeapSize behaviour (body comment at line 456, no file named) | GPL-3.0 |
| `include/nxrt/frame_limiter.h` | Blur Busters G-SYNC 101 guidance (the VRR cap formula refresh - refresh^2 / 3600; a published rule, no code) | n/a |
| `src/gfx/vk_device.cpp` | SuperMarioWonderRecomp `docs/nvn/DEBUG-2.md` entries 69 (NVIDIA desktop crash on an ASTC image) and 70 (integrated GPU listed first), ideas only, code written from scratch | MIT |
| `src/gfx/nvn/nvn_loader.cpp` | smo-recomp `runtime/gfx/nvn_stub.c` (idea: log the first calls of an unimplemented entry point with the caller, count the rest); the argument decoding by signature class is new | GPL-3.0 |
| `src/gfx/nvn/nvn_table.inc`, `src/gfx/nvn/nvn_sizes.inc`, `scripts/gen_nvn_table.py` | Generated. Function names, argument classes and object sizes read from mp1r-practice-mod `src_framework/nvn/nvn.h` and `nvn_FuncPtrBase.h` (nvn.h carries an MIT notice, Copyright (c) 2020 h1k421; the repository itself is GPL-2.0); extra names from smo-recomp and ssbu-recomp `runtime/` (GPL-3.0), SuperMarioWonderRecomp `runtime/src/nvn` (MIT) and LASRecomp `runtime/nvn` (MIT). Names, types and sizes are facts of the NVN interface; no source text is copied | MIT; GPL-2.0; GPL-3.0; MIT |
| `src/gfx/nvn/third_party/nvn/nvn.h` | mp1r-practice-mod `src_framework/nvn/nvn.h`, copied with its MIT notice (Copyright (c) 2020 h1k421); corrections noted in the file: the three `*GetMemoryPool` typedefs and two getters (`nvnMemoryPoolBuilderGetMemory`, `nvnCommandBufferGetMemoryCallbackData`) return pointers | MIT |
| `src/gfx/nvn/nvn_shaders.h`, `nvn_shaders.cpp` | SuperMarioWonderRecomp `runtime/src/nvn/nvn_shaders.{h,cpp}` (MIT, Copyright (c) 2026 BelmanteGu): SHA-1, SPIR-V reflection, the harness resource parser and the support buffer layout (itself from Ryujinx `SupportBuffer.cs`, MIT) adapted; the cache class, the geometry stage and the used-descriptor filter are new | MIT |
| `src/gfx/nvn/api_vertex.cpp`, `api_builders.cpp`, `api_sampler.cpp`, `api_texture_builder.cpp`, `api_blend_color.cpp`, `api_depth_poly_ms.cpp`, `api_memory.cpp`, `api_device.cpp` | smo-recomp `runtime/gfx/nvn_gl.c` and `nvn_stub.c`: object layouts, bit packings and defaults checked (they ran a real game), no code copied; `nvn_device_info.inc` values from the smo device table (`nvn_stub.c`, API version from the game itself) | GPL-3.0 |
| `src/gfx/nvn/api_cmdbuf.cpp`, `nvn_cmd_handles.cpp` | SuperMarioWonderRecomp `docs/nvn/DEBUG.md` #1, #26 and `DEBUG-2.md` #90, #91 (the command memory and handle lifetime rules); code new | MIT |
| `src/gfx/nvn/nvn_gpu.cpp`, `nvn_gpu_pool.cpp`, `nvn_gpu_texture.cpp`, `nvn_replay.cpp`, `nvn_pipeline.cpp`, `nvn_present.cpp` | Design only: smo-recomp `docs/architecture.md` (record on game threads, replay on one render thread) and SuperMarioWonderRecomp `docs/NVN.md`, `docs/nvn/DEBUG.md`, `DEBUG-2.md`, `TRANSLATOR.md` (pitfall list, binding scheme); Ryujinx `Ryujinx.Graphics.Vulkan` binding scheme through the harness; `VK_EXT_external_memory_host` import measured here. Code written from scratch | GPL-3.0; MIT |
| `src/gfx/nvn/nvn_texture_layout.cpp`, `nvn_texdata.cpp` | tools/tiling (`tegra_tiling.h`, compiled in as source) and tools/textures (`astc2bc7.h`, linked as prebuilt libraries); layout rules cross-checked against SuperMarioWonderRecomp `docs/nvn/TILING.md` | GPL-3.0-or-later; MIT |
| `src/gfx/nvn/nvn_spirv_patch.cpp` | SuperMarioWonderRecomp `runtime/src/nvn/nvn_spirv_patch.cpp` (MIT, Copyright (c) 2026 BelmanteGu): the idea of rewriting a translated module's declarations when the pipeline needs it (there for integer vertex inputs); the two rewrites here (missing varyings, dual-source output) and the code are new | MIT |
| `src/gfx/nvn/nvn_present_pass.cpp`, `nvn_mask_clear.cpp`, `present_shaders.inc`, `mask_clear_shaders.inc` | Written from scratch; SPIR-V generated from GLSL in `scripts/gen_*_shaders.py` with glslc | GPL-3.0-or-later |
| `../tools/shaders/harness/translator/spirv-pixld-*.patch` | Patches to the Ryujinx shader translator (MIT, Copyright Ryujinx Team and Contributors); context lines are Ryujinx source | MIT |
| `src/gfx/scene.cpp` | tools/tiling (`tegra_tiling.h`, compiled in as source from the tools repository) for the block-linear round trip of the test texture | GPL-3.0-or-later |
| `src/services/acc.cpp` | ScarletNX `src/nx/hle/services/acc.c` (command table, one-local-user answers, profile timestamp, GetAccountId formula, IAsyncContext result; adapted); Ryujinx `src/Ryujinx.HLE/HOS/Services/Account/Acc` (IsUserRegistrationRequestPermitted, IProfile layout, NullArgument check; adapted) | GPL-3.0-or-later; MIT |
| `src/services/am.cpp` | ScarletNX `src/nx/hle/services/am.c` and `am.swipc` (command table, message queue, lock accessor, audio volumes, save data rules, launch parameter storage; adapted); Ryujinx `src/Ryujinx.HLE/HOS/Services/Am` (result codes, LaunchParameterKind, preselected user layout, GamePlay command id; adapted); SuperMarioWonderRecomp `runtime/src/svc_am.cpp` (window controller applet resource user id; adapted) | GPL-3.0-or-later; MIT; MIT |
| `src/services/audio_out.cpp` | ScarletNX `src/nx/hle/services/audio.c` (command table, buffer protocol, refusal of a second Start, release on Stop and Flush; adapted; its audout part is ported from Eden); ryubing `src/Ryujinx.Horizon/Sdk/Audio/Detail/AudioOut.cs` and `AudioOutManager.cs` (channel-count rule, Flush result; adapted) | GPL-3.0-or-later (audout part from Eden, GPL-2.0-or-later); MIT |
| `src/services/fs.cpp`, `src/services/fs_volume.cpp`, `src/services/fs_volume.h` | smo-recomp `runtime/fs/nnfs.c` (committed folder + copy-on-write work folder + tombstones + a commit decided by one rename, recovery by roll-forward: the design only, code written from scratch); ScarletNX `src/nx/hle/filesystem/fs.swipc` (fsp-srv command table); Ryujinx `src/Ryujinx.HLE/HOS/Services/Fs` (result codes, save data attribute layout; MIT); Switchbrew Error codes (fs results) | GPL-3.0; GPL-3.0-or-later; MIT; n/a (facts) |
| `src/services/hid_shm.h` | Ryujinx `src/Ryujinx.HLE/HOS/Services/Hid/Types/SharedMemory` (shared memory section layouts and sizes; adapted) | MIT |
| `src/services/timezone.h` | Ryujinx `src/Ryujinx.HLE/HOS/Services/Time/TimeZone/TimeZoneRule.cs` (the 0x4000-byte rule layout) | MIT |
| `src/services/audren/**` | Ryujinx.Audio (Ryubing fork, `src/Ryujinx.Audio/Renderer/**`, `Constants.cs`, `Integration`): the audio renderer ported file by file to C++ (parameter structs, server state, command generation, DSP commands, resampler, effects); each header names its C# file | MIT |
| `src/services/fs_romfs.cpp` | yuzu `src/core/file_sys/fsmitm_romfsbuild.cpp` (table layout, entry sizes, name hash, bucket count rule; adapted); ScarletNX `src/nx/hle/filesystem/fs.c` (same rules, unsigned name bytes; adapted) | GPL-2.0-or-later; GPL-3.0-or-later |
| `src/services/hid.cpp` | Ryujinx `Ryujinx.HLE/HOS/Services/Hid` (IHidServer.cs command ids, argument order and results; HidDevices/NpadDevices.cs pad setup and lifo writes; Hid.cs stick threshold; HidServer/HidUtils.cs NpadIdType mapping; Types/SharedMemory layouts; adapted); ScarletNX `src/nx/hle/services/hid.swipc` (command table; adapted) | MIT; GPL-3.0-or-later |
| `src/services/logfault.cpp` | Ryujinx `src/Ryujinx.Horizon/LogManager/Ipc/LmLogger.cs` (message assembly, TLV reading, 5000-character cap), `src/Ryujinx.Horizon/LogManager/Types/LogPacket.cs` (line fields), `src/Ryujinx.HLE/HOS/Services/Fatal/IService.cs` (report layout, CPU register names); adapted, written for this runtime | MIT |
| `src/services/misc.cpp` | ScarletNX `src/nx/hle/services/misc.swipc`, `ldr.swipc` and `misc.c` (command ids, argument layouts, no-device result constants; adapted); ryubing `src/Ryujinx.HLE/HOS/Services` (cross-checked: Ro, Spl, Caps, Ectx, Ptm/Pcm, Ns/Aoc, Hid/Irs, Mii, Nfc) | GPL-3.0-or-later; MIT |
| `src/services/network.cpp` | ScarletNX `nifm.swipc`, `bsd.swipc`, `ssl.swipc`, `dns.swipc`, `ldn.swipc` and `misc.swipc` (pctl, friend, prepo, bcat, ngct, nsd): command ids, names and layouts; Ryujinx `src/Ryujinx.HLE/HOS/Services/` (Nifm, Sockets/Bsd, Ssl, Nim/Ntc, Notification, Ldn, Pctl, Ngct, Time result codes): offline answers and result codes; adapted | GPL-3.0-or-later; MIT |
| `src/services/network.cpp`, resolver answers | Eden `src/core/hle/service/sockets/sfdnsres.cpp` and `sockets.h` (form of the two answers, error numbers; adapted) | GPL-3.0-or-later |
| `src/services/bsd_loopback.cpp` | written for this runtime; command layouts from Switchbrew, what a console answers from amberlith's test cases (facts) | GPL-3.0-or-later |
| `src/services/hwopus_session.cpp` | Lichii `src/core/hle/service/audio/hardware_audio_codec.cpp` and `hardware_audio_codec_protocol.h` (commands, layouts, checks, results; adapted) | GPL-3.0-or-later |
| `src/services/pl.cpp` | ScarletNX `src/nx/hle/services/pl.c` (font ordering, answers for an unknown font type; adapted); Ryujinx `src/Ryujinx.HLE/HOS/Services/Sdb/Pl/SharedFontManager.cs` and `ISharedFontManager.cs` (slot order, offsets, magic, size XOR, BFTTF decryption; adapted); DejaVu Sans `assets/fonts/DejaVuSans.ttf` as the fallback font (not copied into the sources) | GPL-3.0-or-later; MIT; Bitstream Vera licence (DejaVu fonts) |
| `src/services/power.cpp` | ryubing (Ryujinx fork) `src/Ryujinx.HLE/HOS/Services/Apm/*.cs` and `Ptm/Psm/*.cs` (command ids, per-mode default configuration, InvalidParameters result; adapted); Switchbrew APM and PTM pages (facts) | MIT; n/a (facts) |
| `src/services/settings.cpp` | ScarletNX `src/nx/hle/services/set.c` and `set.swipc` (language order, region mapping, firmware version layout, settings-item lookup; adapted); Ryujinx `Settings/ISettingsServer.cs`, `ISystemSettingsServer.cs`, `ResultCode.cs` and `NxSettings.cs` (not-found and buffer-size handling, settings table, result module 105; adapted) | GPL-3.0-or-later; MIT |
| `src/services/time.cpp` | ryubing `src/Ryujinx.HLE/HOS/Services/Time` (`TimeSharedMemory.cs` offsets and lifo index rule; `IStaticServiceForGlue.cs` command ids; `ISystemClock.cs`, `ISteadyClock.cs`, `ITimeZoneServiceForGlue.cs`, `ITimeZoneServiceForPsc.cs` command ids and layouts; `Types/TimePermissions.cs` write masks; adapted); ScarletNX `src/nx/hle/services/time.swipc` (cross-check of command ids and struct sizes) | MIT; GPL-3.0-or-later |
| `src/services/timezone.cpp` | ryubing (Ryujinx fork) `src/Ryujinx.HLE/HOS/Services/Time/TimeZone/TimeZone.cs` and `TimeZoneRule.cs` (rule layout, goback/goahead extension, time-type checks; adapted); tzcode `localtime.c` (localsub and time2 behaviour followed) | MIT; public domain (tzcode) |
| `src/services/vi_nv.cpp` | ScarletNX `src/nx/hle/services/vi.swipc`, `vi.c`, `nvdrv.swipc` and `nvdrv.c` (command table, layouts; adapted); Eden and yuzu (parcel and buffer-queue layouts that `vi.c` takes from them); Ryujinx `src/Ryujinx.HLE/HOS/Services/{Vi,Nv,SurfaceFlinger}` (MIT) | GPL-3.0-or-later; GPL-2.0-or-later (Eden, yuzu); MIT |

Third-party code fetched at configure time (graphics shell). Each archive is downloaded by URL and checked against a SHA256 in `cmake/gfx_deps.cmake`; notices are in THIRD_PARTY_NOTICES.md.

| Component | Pin | URL / SHA256 | Licence |
|---|---|---|---|
| SDL3 | 3.4.18 (released 2026-10-02), built from source, static | github.com/libsdl-org/SDL release-3.4.18 `SDL3-3.4.18.tar.gz`, 9c75cf16330322c217dedd2e0609f1124f1b54b8633e763467b4684d0f4334a3 | zlib |
| Vulkan-Headers | vulkan-sdk-1.4.363.0 | github.com/KhronosGroup/Vulkan-Headers tag archive, f4be95220ff0ee0b1c620301ff4fe9ae48592d71f4c30f2d5c571351a153ae81 | Apache-2.0 OR MIT |
| volk | vulkan-sdk-1.4.363.0 | github.com/zeux/volk tag archive, 889b90fdcbe9cee7b118339d640c6895b7be5c920d309c44b744692063275b3d | MIT |
| VulkanMemoryAllocator | v3.4.0 | github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator tag archive, ce9a61ea5e72284ac9ccc152c214eef381ab57bfd7383f20232e5a652e3afda6 | MIT |
| Dear ImGui | v1.92.9b | github.com/ocornut/imgui tag archive, e1c46d676c2bcb7ced847ba27f50553e33a19db97b3cadaec7f8be64449139f8 | MIT |

The Vulkan SDK (validation layer, `glslc` for `scripts/gen_scene_shaders.py`) is a development tool and is not shipped.

External specifications used as references:

- Itanium C++ ABI, "Exception Handling" (https://itanium-cxx-abi.github.io/cxx-abi/abi-eh.html) and its RTTI chapter: personality contract, landing pad registers (x0 exception, x1 selector), typeinfo class layouts. Cited in `include/nxrt/eh.h` and `src/eh/`.

- Switchbrew IPC_Marshalling page (https://switchbrew.org/wiki/IPC_Marshalling): HIPC layouts, cited in `include/nxrt/hipc.h`. No code copied.
- Switchbrew SVC page (https://switchbrew.org/wiki/SVC): SVC numbers, names and calling convention, cited in `src/kernel/svc_names.inc` and `include/nxrt/svc.h`. No code copied.
- Atmosphere libvapours `svc_results.hpp`: numeric result values, cited in `include/nxrt/kernel.h`. Values only.
- libnx `sf/hipc.h` and `sf/cmif.h`: layouts. The packing functions in `tests/tools/gen_hipc_vectors.py` are re-implemented from these headers, as that script's header states, so this is not "no code copied". libnx is ISC licensed; its notice is in THIRD_PARTY_NOTICES.md.
