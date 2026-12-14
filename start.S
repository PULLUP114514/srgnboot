/* SPDX-License-Identifier: GPL-2.0-or-later */
.section .text.entry, "ax"
.global _start
_start:
    .option push
    .option norvc
    j boot_entry
    .global falcon_fel_payload_entry
falcon_fel_payload_entry:
    j maintenance_entry
#ifdef SRGNBOOT_QC_DDR
    .global srgnboot_qc_linux_entry
srgnboot_qc_linux_entry:
    j qc_linux_entry
#endif
    .option pop

    /* BootROM enters at 0x60; the FEL and QC jump table stays at that address. */
    .org 0x18
    .ascii "BI01"
    .word 768
    .global srgn_bootinfo
srgn_bootinfo:
    .zero 768

boot_entry:
    li t0, 0x20008
    lw t1, 0(t0)
    li t0, 0x4c45462e  /* .FEL, written by the host */
    beq t0, t1, dram_for_fel
    li t0, 0x0709011c
    lw t1, 0(t0)
    li t2, 0x4d53544d
    bne t1, t2, 1f
    sw zero, 0(t0)
    fence iorw, iorw
    csrw 0x7c1, zero
    fence.i
    li t0, 0x20
    jr t0
1:
    li a1, 0
    j setup

maintenance_entry:
    li a1, 1
#ifdef SRGNBOOT_QC_DDR
    j setup
qc_linux_entry:
    li a1, 2
#endif
setup:
    csrci mstatus, 8
    csrw mie, zero
    csrw 0x7c1, zero
    fence.i
    .option push
    .option norelax
    la gp, __global_pointer$
    .option pop
    la sp, __stack_top
    la t0, __stack_bottom
    li t1, -1
3:
    sd t1, 0(t0)
    addi t0, t0, 8
    bltu t0, sp, 3b
    la t0, falcon_trap_entry
    csrw mtvec, t0
    la t0, __bss_start
    la t1, __bss_end
1:
    bgeu t0, t1, 2f
    sd zero, 0(t0)
    addi t0, t0, 8
    j 1b
2:
    rdtime a0
    tail falcon_main

/* The ROM can resume USB transfers only with its own stack and trap state. */
dram_for_fel:
    mv t0, sp
    .option push
    .option norelax
    la sp, __stack_top
    .option pop
    addi sp, sp, -64
    sd t0, 0(sp)
    sd ra, 8(sp)
    sd gp, 16(sp)
    csrrci t0, mstatus, 8
    sd t0, 24(sp)
    csrrw t0, mie, zero
    sd t0, 32(sp)
    csrr t0, mtvec
    sd t0, 40(sp)
    csrw 0x7c1, zero
    fence.i
    .option push
    .option norelax
    la gp, __global_pointer$
    .option pop
    la t0, falcon_trap_entry
    csrw mtvec, t0
    call falcon_dram_for_fel
    ld ra, 8(sp)
    ld gp, 16(sp)
    ld t1, 24(sp)
    ld t2, 32(sp)
    ld t3, 40(sp)
    ld sp, 0(sp)
    fence.i
    csrw mtvec, t3
    csrw mie, t2
    csrw mstatus, t1
    ret

.balign 4
falcon_trap_entry:
    csrr a0, mcause
    csrr a1, mepc
    csrr a2, mtval
    la sp, __stack_top
    tail falcon_trap
