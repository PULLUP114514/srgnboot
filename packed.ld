/* SPDX-License-Identifier: GPL-2.0-or-later */
OUTPUT_ARCH(riscv)
ENTRY(_start)
MEMORY {
    SRAM (rwx) : ORIGIN = 0x20060, LENGTH = 0xdfa0
    DDR (rwx) : ORIGIN = 0x43000000, LENGTH = 1M
}
PHDRS { code PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); late PT_LOAD FLAGS(5); }
SECTIONS {
    .text : {
        KEEP(*(.text.entry))
        EXCLUDE_FILE (*late.o) *(.text .text.*)
    } > SRAM :code
    .rodata : { *(.rodata.touch_digest) EXCLUDE_FILE (*late.o) *(.rodata .rodata.* .srodata.*) } > SRAM :code
    .data : { EXCLUDE_FILE (*late.o) *(.data .data.* .sdata .sdata.*) } > SRAM :data
    PROVIDE(__global_pointer$ = ADDR(.data) + 0x800);
    .bss (NOLOAD) : {
        . = ALIGN(8);
        __bss_start = .;
        EXCLUDE_FILE (*late.o) *(.bss .bss.* .sbss .sbss.* COMMON)
        . = ALIGN(8);
        __bss_end = .;
    } > SRAM :data
    __packed = __bss_end;
    __logo_append = 0x2e000;
    __stack_top = 0x40000;
    __stack_bottom = 0x3e000;
    .late : {
        __late = .;
        *late.o(.text .text.* .rodata .rodata.* .srodata.* .data .data.* .sdata .sdata.*)
        __late_end = .;
    } > DDR :late
    .late_bss (NOLOAD) : {
        __late_bss = .;
        *late.o(.bss .bss.* .sbss .sbss.* COMMON)
        __late_bss_end = .;
    } > DDR :late
}
