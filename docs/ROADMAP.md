# What is not in Meridian yet

Work seen in other projects that would help here and has not been brought in, with where to find it. What was taken over is in
[CREDITS.md](../CREDITS.md). Gains are what the source reports; none was measured here. Check a source's licence before copying: this list names
ideas, and some of these projects allow no more than that.

## First

- **Play the existing ports on it.** Only then is it known whether the pieces work together.
- **Windows on a real PC.** It builds from Linux and its tests ran under Wine, on software Vulkan and without films. Two faults of the platform to look at
  with it: a page fault that loses the upper halves of the ymm registers (OpenSmash-Ultimate 8bd2425a), and NVIDIA's shader compiler reading
  past the stack on RTX 50 cards (OpenSmash-Ultimate 83612818, 9b844c9c).
- **ThreadSanitizer and AddressSanitizer builds** of the runtime (HK47196/xcx-switch2-port 6d0bf04d82, fedebuonco/nxrt `tests/run-tsan.sh`).

## Speed

| What | Seen in |
|---|---|
| Profile-guided builds of the lifted code (+4 % in one scene) | jmars125/xcx-recomp 437aaf86, bfe76754; AksharDP/xc2-recomp eec3a47 |
| Vector operations with one NaN lane without falling back to scalar code | XC3-PC-PORT 442a44e20 |
| Pacing locked to the screen's measured refresh | Cloudiny 1034963d8 |
| Splitting submissions when the presents wait | Cloudiny 47e4d6eb4 |
| A thread of its own for the controllers; SDL calls can take 50 to 600 ms while a pad drops off | totk-pc-recomp 87a71e3a0d, metroid-prime-4 a89c7e93 |
| Background threads away from the game's cache group; clock help on Linux laptops | totk-pc-recomp a5b5519619, 9f5427273a |
| Borderless windows that let an AMD card keep its clock on Windows | totk-pc-recomp 5fa5a1ea41 |
| Another clock when Windows keeps time by the HPET | OpenSmash-Ultimate 5004359c |
| Less memory used at start on small PCs | ssbu-recomp b798a9b1 |
| Lifted code compiled without LLVM's loop load elimination (353 to 253 s) | smo-recomp f3d38d1b |

## Correctness

| What | Seen in |
|---|---|
| Separate texture and sampler binds: accepted, then ignored | nxrt `runtime/nvn/cmdbuf.c`, Monado-Reborn 8488de9507 |
| A released lock that its waiter gets before the releaser can take it again | ScarletNX 36e144c73 |
| A table of driver faults by driver, version and GPU, in place of checks spread over the code | age-of-decomp 3f8c747 |
| Swizzles across a pixel quad kept as quad operations | PokeV c858716e |
| Helper invocations that never leave a loop | ScarletNX d48364cc6 |
| HDR "auto" when the screen hangs on another GPU than the one in use (Windows) | XC3-PC-PORT c5b567320 |
| Half-precision fused multiply-add rounds twice in converted shaders | found here |

## Features

| What | Seen in |
|---|---|
| One player per controller | KAR 5627eb897 |
| Gyro behind Steam Input, learning the resting offset, `gamecontrollerdb.txt` | totk-pc-recomp f2cf17f8a4, 7d787de7f3 |
| Local wireless play over a LAN | OpenSmash-Ultimate 2a9e0eb0 |
| Code patches of mods (`.ips`, `.pchtxt`), applied when lifting | AgeOfCalamity 29f71d7e |
| Mods with code of their own behind a stable C interface | SpaceAnimals `docs/PLUGIN-ABI.md` |
| A limiter for mixes that go over full scale | AgeOfCalamity 54d8b21a |
| The Switch 2's mesh shaders and shading rate image | ScarletNX 96df68ede, 49405cc4d |

## Other systems

- **ARM64 processors and macOS:** x86 intrinsics sit in about ten files, and memory code assumes 4 KiB pages. The first step is one header for the
  intrinsics (ideas: hayarigami-recomp, paroquet 74cf3670a).
- **Vulkan 1.2** with extensions, for older cards and phones (pokopia-recomp fcc854a4d, 1263cf40d).

## Inside the repository

- Settings and effects that only one game has, still in the base: see [GAME_BOUNDARY.md](../runtime/docs/GAME_BOUNDARY.md).
- Descriptions for the settings in [CONFIG_MORE.md](../runtime/docs/CONFIG_MORE.md).
- A list of the console functions a game needs and Meridian lacks, before its first start.
