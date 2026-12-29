# Known gaps in the lifter

First written by drakolordx7 for [nxrecomp](https://github.com/drakolordx7/nxrecomp) (GPL-3.0-or-later); kept up to date here.

## Behaviour that differs from the console

| Gap | What happens | Why it is acceptable now / what would close it |
|---|---|---|
| FPCR in part | Rounding mode (RMode) and flush-to-zero (FZ) are put into the host's MXCSR by `nx_set_fpcr` (ctx.h). Default NaN (DN) and AHP are kept but change nothing: a NaN keeps its payload. x86 decides whether a result is tiny after rounding, Arm before, so with FZ a result right at the smallest normal number can differ. Conversions to half precision follow RMode on processors with F16C only, and `fcvt` from double and the half multiply-accumulates always round to nearest. With FZ, the larger or smaller of a subnormal number and a zero of the other sign may be the wrong zero. | Games set FZ, hardly ever DN. `tests/a64_gaps.inc` lists the cases of the instruction tests that show it. |
| FPSR in part | IOC, DZC, OFC, UFC and IXC are the host processor's own marks, read when the game reads FPSR (`nx_get_fpsr`, ctx.h); work of the runtime on the same thread can leave marks too. QC (saturation) and IDC are never set. 6 known-answer cases that read QC are reported as FPSR-not-modelled; the differential test does not compare FPSR. | Four games looked at read FPSR only in the SDK's C library, which has no use for QC. Setting QC would keep the compiler from using packed instructions for every saturating operation. |
| Exclusive monitor | `ldxr` remembers the address, the value and a generation of the word; `stxr` succeeds if the word still holds the value and, where the code touches other memory between the two, no exclusive store went to it since. A plain store that writes the same value again is not noticed, nor is a store to a neighbouring address in the same granule. | Lock-free lists keep their entries (`tests/exclusive.cpp`). |
| Memory ordering | `dmb` / `dsb` are sequentially consistent fences, `ldar` / `stlr` are acquire / release atomics, LSE atomics are seq_cst. Plain loads and stores are plain `memcpy`s: the C++ compiler may reorder or merge them as it likes between fences, and x86's store-to-load reordering is not forbidden. | Correct code that synchronises through the instructions above works. Racy code that relies on the A57's actual behaviour without barriers is not reproduced. |
| Alignment and permission faults | An unaligned `ldxr`, `ldar`, atomic or pair does not fault; unaligned ordinary accesses work as on the console (normal memory). Writes to read-only guest memory fault as host access violations, not as guest exceptions. | The runtime's crash report names the guest function. |
| System registers | Inline: TPIDR_EL0, TPIDRRO_EL0, FPCR, FPSR, NZCV, DCZID_EL0 (0x10: DC ZVA prohibited), CTR_EL0 (0x8444c004). Every other `mrs` / `msr` calls `guest_mrs` / `guest_msr` (the runtime answers: counter, ID registers). `dc civac`, `dc cvac`, `ic` are no-ops. | DCZID / CTR are constants of the A57 and are not compared with Unicorn (it reports different values). |
| WFE and YIELD wait for nothing | `wfe` and `yield` do not stop the host thread: they call `nx_spin_hint(1)` and `nx_spin_hint(0)` (ctx.h), which call the function in `nx_spin_hook` when the runtime has set one and are an x86 `pause` otherwise. The guest state does not change; `sev`, `sevl` and `wfi` are still no-ops. | The console pauses the core until an event; the runtime's hook hands the host processor to another ready thread, which is all a spin-wait loop needs. Without a hook a loop that waits for a thread on the same host processor spins until the scheduler preempts it. |
| Pointer authentication, BTI | Signing does nothing and checking never fails, in the hint space and in the register forms; `retaa` / `retab` return. `braa`, `blraa` and `ldraa` are not lifted. | No game module seen so far contains the three. |
| setjmp / longjmp | Found by name (`setjmp`, `_setjmp`, `sigsetjmp`, ...): a function that calls it is entered through `nx_catch_call`, and the library's own `longjmp` lands behind the call (`runtime/src/eh/catch_call.cpp`). A call through a pointer, or a library linked in without symbols, is not found. | The SDK's PNG and JPEG readers leave a damaged picture this way. |
| Self-modifying code | Not supported except through site lists (`patch`, `dynimm`) at known addresses. | Switch code is not self-modifying, and the SDK has no JIT. |
| Direct branches out of the module | A direct `b` / `bl` to an address outside this module's `.text` becomes `call_indirect(c, addr)`. | Such branches are not produced by a compiler between NSOs. |

## Coverage of the instruction space

- ARMv8.0 (Cortex-A57, Switch 1) with AES, SHA-1, SHA-256, PMULL and CRC32, and the ARMv8.1 LSE atomics: lifted.
- What the Cortex-A78C of the Switch 2 adds: half-precision arithmetic, dot products and rounding doubling multiply-accumulate are lifted by
  `nxrecomp/lift/tier2/x_a78.py`. SHA-512, SHA-3 and SM4 are in `tier2/ext.py`. SM3 and `sb` are not lifted.
- SVE, SME, BF16, I8MM: not lifted, and not in the console's processors. A word that is not lifted becomes `guest_unimpl`, which names its address.

## Tests

`recomp/tests` (CTest `lifter_*`) runs without a game: single instructions with results taken from a processor (ScarletNX), the Switch 2
additions with results worked out from the Arm manual, the packed helpers against the element code, the exclusive monitor on eight threads,
calls and returns. `runtime/tests/lift` (CTest `lift_*`) compiles small C++ programs for AArch64 and runs them lifted.

`recomp/oracle` is the original's comparison with Unicorn: 11,603 instruction shapes and 565,061 tests at the time it was written. It needs the
Python package `unicorn`; its programs run from CTest when that is installed. The instruction comparison (`difftest`, `ka`, `hooks`) still
starts the Windows tools only.
