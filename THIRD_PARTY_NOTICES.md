# Third-party notices

Meridian is GPL-3.0-or-later as a whole (`LICENSE`). Where its own code comes from, project by project, is in `CREDITS.md`; this file lists
the parts under other licences. `runtime/THIRD_PARTY_NOTICES.md` has the full notices of the runtime. 

## In this repository

| component | path | licence |
|---|---|---|
| Fixes from related recompilations under MIT (listed in `CREDITS.md`) | `runtime`, `recomp` | MIT: `licenses/LICENSE.related-recomps.MIT` |
| nxnative, Opus handling | the idea; its code is in the Xenoblade ports | MIT: `LICENSE.nxnative.MIT` |
| zlib 1.3.1, `inffast.c`, altered | `runtime/src/core/zlib_fast.cpp` | Zlib, Copyright (C) 1995-2017 Mark Adler (the text is in the file) |
| `nvn.h` | `runtime/src/gfx/nvn/third_party/nvn` | MIT, Copyright (c) 2020 h1k421 |
| AMD FidelityFX API headers, FSR SDK 2.4.0 | `runtime/third_party/amd_ffx_api` | MIT (its `LICENSE.txt`) |
| AMD FidelityFX API headers, frame generation | `runtime/third_party/amd_ffx_api_fg` | MIT (its `LICENSE.txt`) |
| NVIDIA Image Scaling | `runtime/third_party/nvidia_nis` | MIT (its `LICENSE.txt`) |
| NVIDIA Streamline headers | `runtime/third_party/nvidia_streamline` | MIT (its `license.txt`) |
| ffnvcodec headers | `runtime/third_party/ffnvcodec` | MIT (in each file) |
| DejaVu Sans | `runtime/assets/fonts` | Bitstream Vera, public domain additions: `LICENSE-DejaVu.txt` |
| Source Han Sans | `runtime/assets/fonts` | SIL OFL 1.1: `LICENSE-SourceHanSans.txt` |
| Kenney input prompts | `runtime/assets/prompts` | CC0 |
| Shader converter | `tools/shader-converter`, from `tools/shaders` of [xc2-ns2-recomp](https://github.com/weile10000/xc2-ns2-recomp) | GPL-3.0-or-later; its sources in `tools/shader-converter/licenses` |
| Ryujinx / Ryubing: `Ryujinx.Graphics.Shader`, `Ryujinx.Common`, `Spv.Generator` | `tools/shader-converter/third_party/ryubing` | MIT (its `LICENSE.txt`) |
| Mesa NAK: encoders turned into decode rules, no source copied | `tools/shader-converter/ampere/decoder` | MIT: `tools/shader-converter/licenses/LICENSE.mesa-nak.MIT` |
| Tiling tables from Ryujinx / Ryubing and SuperMarioWonderRecomp | `tools/tiling` | MIT: `tools/tiling/licenses` |
| Texture encoders (astcenc, bc7e, bc7enc_rdo, LodePNG) | used by `tools/textures`; `tools/textures/THIRD_PARTY.md` | Apache-2.0 and others: `tools/textures/licenses` |
| Instruction tests of ScarletNX | `recomp/tests/a64_ported_cases.h` | GPL-3.0-or-later |

## Fetched at build time

| component | fetched by | licence |
|---|---|---|
| SDL3 | `runtime/cmake/gfx_deps.cmake` | Zlib |
| Vulkan-Headers | idem | Apache-2.0 |
| volk | idem | MIT |
| VulkanMemoryAllocator | idem | MIT |
| Dear ImGui | idem | MIT |
| zstd | `runtime/cmake/deps_dir.cmake` | BSD-3-Clause |
| astc-encoder / bc7enc_rdo | texture transcoder step | Apache-2.0 / MIT |

## External tools the build expects on the machine

The Visual Studio Build Tools / MSVC runtime, LLVM (clang-cl, llvm-lib), CMake, Ninja, the .NET SDK, the Vulkan
SDK (spirv-as / spirv-dis / spirv-val / glslc), NASM and Python are used but not redistributed here; each carries
its own licence.

## Game code and assets

Not included, not licensed here. The lifted C++ that the build produces from the game's NSO modules is derived
from copyrighted code and is **not** covered by this repository's licence; do not redistribute builds.
