// SPDX-License-Identifier: GPL-3.0-or-later
// The first bytes of an NRO: where MOD0 is, and room for the header build_nso.py writes.
    .section .text.start, "ax"
    .globl _start
_start:
    .word 0
    .word __mod0 - _start
    .space 0x78
#ifdef HEADER_PAGE
    .space 0xF80
#endif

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
