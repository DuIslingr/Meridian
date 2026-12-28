// SPDX-License-Identifier: GPL-3.0-or-later
// The first instructions of a module: what Horizon expects at its start, then program_main(x0, x1 = the main thread's handle).
    .section .text.start, "ax"
    .globl _start
_start:
    b 1f
    .word __mod0 - _start
1:  stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl program_main
    ldp x29, x30, [sp], #16
    ret

    .section .mod0, "a"
    .globl __mod0
__mod0:
    .ascii "MOD0"
    .word __dynamic_start - __mod0
    .word __bss_start - __mod0
    .word __bss_end - __mod0
    .word __eh_frame_hdr_start - __mod0
    .word __eh_frame_hdr_end - __mod0
    .word 0
