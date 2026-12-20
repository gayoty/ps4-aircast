/* SPDX-License-Identifier: GPL-3.0-or-later
 * Adapted from ps4-payload-dev/elfldr bin_x86_64.x (Copyright (C) 2025 John Törnblom) */
OUTPUT_FORMAT("elf64-x86-64")
OUTPUT_ARCH(i386:x86-64)

PHDRS {
  ph_all PT_LOAD;
}

SECTIONS {
  _start = .;
  .text : {
    *(.text.entry)
    *(.text .text.*)
    *(.rodata .rodata.*)
    *(.data .data.*)
    *(.bss .bss.*)
    *(COMMON)
  } : ph_all
}
