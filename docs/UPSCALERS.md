# Upscalers

What the settings menu offers under **Upscaler**, and what each needs. Without any of the files below, AMD's FSR 3.1 is there, built in, for
every graphics card.

| Upscaler | Graphics cards | Needs |
|---|---|---|
| FSR 3.1 | all | nothing |
| FSR 4 | AMD cards that AMD's FSR 4 supports | ffx-vk-linux and two files of AMD's FidelityFX SDK (below) |
| DLSS | NVIDIA RTX | NVIDIA's NGX SDK when the port is built (below) |
| Off | all | - |

## FSR 4 on Linux

[ffx-vk-linux](https://github.com/DuIslingr/ffx-vk-linux) runs AMD's own Windows files in a native Linux program. When it is missing or does not
start, the built-in FSR 3.1 is used, and the log says why.

1. Build `libffx_vk_linux.so` as its README says and put it in `build/boot/upscalers/fsr3/` of the port.
2. Put `amd_fidelityfx_loader_vk.dll` and `amd_fidelityfx_upscaler_vk.dll` from the FidelityFX SDK v2.4.0 (`Kits/FidelityFX/signedbin`) beside it.
3. Choose **FSR 4** in the settings menu.

For this the port sets `radv_disable_dcc_stores=true` before Vulkan starts, which makes FSR 4 faster with Mesa's driver. A value that is already in
the environment stays.

Keys in `nxrt.ini`, section `[upscale]`:

| Key | Default | Meaning |
|---|---|---|
| `ffx_vk_linux` | empty: the folders above | path of `libffx_vk_linux.so`; `off` keeps the built-in FSR 3.1 |
| `fsr_dll_dir` | empty: the folders above | folder of AMD's files |
| `fsr_version` | `3.1` | `4.1` for FSR 4 |
| `fsr4_model` | empty: the card's own | `lite` for the faster model |
| `radv_disable_dcc_stores` | `auto` | `on` or `off` |

## DLSS on Linux

NVIDIA's NGX SDK is not included and may not be passed on with a build. Put it in `third_party/ngx-sdk` of Meridian (`include/`,
`lib/libnvsdk_ngx.a`, `runtime/`) before you build the port, or name its folder with `-DNXRT_NGX_SDK_DIR=<folder>`.
