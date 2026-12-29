/* SPDX-License-Identifier: GPL-3.0-or-later
   The layout of a Horizon module: code, read-only data, data, each on its own pages, with a MOD0 header the loader finds through the word
   at +4. Linked at 0; position independent. */
ENTRY(_start)
SECTIONS
{
  . = 0;
  .text : { KEEP(*(.text.start)) *(.text .text.*) }
  .plt : { *(.plt) }
  . = ALIGN(0x1000);
  __ro_start = .;
  .mod0 : { KEEP(*(.mod0)) }
  .rodata : { *(.rodata .rodata.*) }
  .hash : { *(.hash) }
  .gnu.hash : { *(.gnu.hash) }
  .dynsym : { *(.dynsym) }
  .dynstr : { *(.dynstr) }
  .rela.dyn : { *(.rela.dyn) }
  .rela.plt : { *(.rela.plt) }
  .eh_frame_hdr : { __eh_frame_hdr_start = .; *(.eh_frame_hdr) __eh_frame_hdr_end = .; }
  .eh_frame : { KEEP(*(.eh_frame)) }
  . = ALIGN(0x1000);
  __data_start = .;
  .dynamic : { __dynamic_start = .; *(.dynamic) }
  .got : { *(.got) }
  .got.plt : { *(.got.plt) }
  .init_array : { *(.init_array .init_array.*) }
  .data : { *(.data .data.*) }
  __data_end = .;
  .bss : { __bss_start = .; *(.bss .bss.*) *(COMMON) . = ALIGN(16); __bss_end = .; }
  /DISCARD/ : { *(.comment) *(.note*) *(.interp) *(.ARM.*) }
}
