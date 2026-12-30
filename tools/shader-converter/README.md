# shader-converter

`spirv_harness` turns the game's own shader code (NVN, Maxwell and Ampere) into SPIR-V for Vulkan. The port uses it twice, both times on
the player's machine and with the player's own dump:

- **at setup**: `addons/monolith/tools/shaders_from_dump.py` takes every shader stored in the dump's archives and converts it (under a minute);
- **while playing**: the runtime (`runtime/src/gfx/nvn/nvn_shader_convert.h`) keeps `spirv_harness --serve` running and hands it each
  shader that has no translation yet. The game puts some of its shaders together at run time, so those are in no file.

No converted shader is part of this repository or of a release.

## Build

```bash
tools/shader-converter/build.sh
```

Needs the .NET 11 SDK, clang and `patch`. The result, `bin/spirv_harness`, is one native program of about 5 MB without other files.

## Use

```bash
spirv_harness --batch <blocks> --out <folder> --jobs 8 --no-val   # a folder written by addons/monolith/tools/shader_blocks.py
spirv_harness --serve                                             # requests on stdin, answers on stdout; format in harness/Serve.cs
spirv_harness --version                                           # raised when the same code is translated differently
```

`--spirv-val <program>` instead of `--no-val` checks every result with the Vulkan SDK's validator.

## Test

```bash
tools/shader-converter/tests/run.sh tools/shader-converter/bin/spirv_harness
```

Converts small programs with known results, runs them on the GPU and compares every bit. `VK_DRIVER_FILES` picks another driver, such as
Mesa's software one.

## Layout

| path | what |
|---|---|
| `harness/` | the program; `translator/` builds Ryujinx's shader translator with the `.patch` files applied to copies |
| `ampere/decoder` | instruction decoder for the Switch 2's Ampere shaders |
| `ampere/frontend` | Ampere instructions to the translator's intermediate code |
| `third_party/ryubing` | the three Ryujinx projects it needs (MIT), from Ryujinx Canary 1.4.4. `Ryujinx.Common` is cut down to what the translator uses; in `Ryujinx.Graphics.Shader`, `Instructions/InstEmitAttribute.cs` has the zero-register fix. All other changes are the `.patch` files |
| `docs/`, `licenses/` | notes on Ampere and the thread-group size; licences of what this is built on |

It comes from `tools/shaders` of [xc2-ns2-recomp](https://github.com/weile10000/xc2-ns2-recomp). Changed here: vector stores that use the
zero register, doubles, packed byte conversions, the rounding of integers to floats, tensor products (HMMA) in packed 16-bit maths, image atomics without a result (SURED), `--serve`, `--version`, and the build as a native program.

What the converter knows it cannot translate is named in the log and in the column `translator_messages` of `results.tsv`; such a shader may draw
wrong. For Switch 1 shaders these are IADD and IMAD with .SAT, IMUL and IMAD with .CC, IMNMX.XLO/.XMED/.XHI, TEX and TXD with .LC, 64-bit CAS, and
image atomics on floats, pairs of halves or 64 bits. For Switch 2 shaders: an image reached by a handle the shader works out.
