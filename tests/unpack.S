/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise the shipped unpacker before any DDR code or constants exist. */
.section .sram,"awx"
.incbin "srgnboot.bin"
.space 65536
.space 8192

.section .arena,"aw",@nobits
.space 65536
.section .ddr,"aw",@nobits
.space 1048576

.text
.global _start
_start:
    li gp, TEST_GP
    li sp, 0x40000
    li a0, TEST_PACKED
    lw a1, 0(a0)
    addi a0, a0, 4
    li a2, 0x43000000
    li a3, TEST_SIZE
    li t0, TEST_UNPACK
    jalr t0
    li t0, TEST_SIZE
    bne a0, t0, fail
    mv a2, a0
    li a0, 1
    li a1, 0x43000000
    li a7, 64
    ecall
    li t0, TEST_SIZE
    bne a0, t0, fail
    li a0, 0
    j done
fail:
    li a0, 1
done:
    li a7, 93
    ecall
