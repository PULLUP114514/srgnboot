/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "recovery/platform.h"

static u8 tx_fifo[64], rx_fifo[64];
static unsigned ntx, nrx;
static u64 ticks;
static u32 sim_read(uintptr_t addr);
static void sim_write(u32 value, uintptr_t addr);
#define TXD tx_fifo[ntx++]
#define RXD rx_fifo[nrx++]
#define mmio_read32 sim_read
#define mmio_write32 sim_write
#define mmio_modify32(a,c,s) sim_write((sim_read(a) & ~(c)) | (s), a)
#define mmio_fence() ((void)0)
#define counter_ticks() (ticks++)
#define mdelay(ms) ((void)0)
#define SRGNBOOT_PACKED
#include "nand.c"

static u8 id[3], cfg, status, opcode, reg;
static u32 clk, count, mode, row, column;
static bool fail_fast, fail_config, bad_marker;

static u32 sim_read(uintptr_t addr)
{
    switch (addr) {
    case PLL_PERIPH0: return BIT(28) | (49 << 8);
    case SPI1_CLK: return clk;
    case FSR: return count;
    default: return 0;
    }
}

static void exchange(void)
{
    assert(count <= sizeof(tx_fifo) && (clk & BIT(31)));
    if (ntx) {
        assert(ntx == count);
        if (ntx == 64) {
            assert(opcode == 2);
            return;
        }
        opcode = tx_fifo[0];
        reg = tx_fifo[1];
        switch (opcode) {
        case 0xff:
            assert(clk == BIT(31));
            cfg = status = 0;
            break;
        case 0x9f: assert(ntx == 2 && !reg); break;
        case 0x1f:
            if (reg == CFG && !fail_config)
                cfg = tx_fifo[2];
            break;
        case 0x0f: break;
        case 6: status |= BIT(1); break;
        case 0x13: case 0x10: case 0xd8:
            assert(ntx == 4);
            row = reg << 16 | tx_fifo[2] << 8 | tx_fifo[3];
            break;
        case 0x6b: case 2:
            column = reg << 8 | tx_fifo[2];
            break;
        default: assert(0);
        }
        return;
    }
    switch (opcode) {
    case 0x9f:
        assert(count == 3);
        memcpy(rx_fifo, id, 3);
        if (fail_fast && (clk & BIT(24)))
            rx_fifo[0] ^= 1;
        break;
    case 0x0f:
        assert(count == 1);
        rx_fifo[0] = reg == CFG ? cfg : reg == STATUS ? status : 0;
        break;
    case 0x6b:
        assert(mode == QUAD_DATA);
        memset(rx_fifo, 0xff, count);
        if (!(cfg & ECC_ENABLE)) {
            assert((column & 0xfff) == PAGE_SIZE && count == 2);
            if (bad_marker)
                rx_fifo[1] = 0;
        }
        break;
    default: assert(0);
    }
}

static void sim_write(u32 value, uintptr_t addr)
{
    switch (addr) {
    case SPI1_CLK: clk = value; break;
    case MBC: count = value; ntx = nrx = 0; break;
    case BCC: mode = value; break;
    case TCR:
        if (value & EXCHANGE)
            exchange();
        break;
    }
}

static int init(u8 vendor, u8 device, u8 ext)
{
    memcpy(id, (u8[]){vendor, device, ext}, 3);
    return falcon_nand_init();
}

int main(void)
{
    u8 page[PAGE_SIZE] = {0};
    for (unsigned i = 0; i < sizeof(chips) / sizeof(chips[0]); ++i) {
        const struct nand_chip *c = &chips[i];
        assert(c->blocks <= MAX_BLOCKS && (c->id_len == 2 || c->id_len == 3));
        assert(!init(c->id[0], c->id[1], c->id[2]) && chip == c);
        bool hyf2 = c->id[0] == 0xc9 && c->id[1] == 0x52;
        assert(nand_one_cycle_75mhz() == hyf2);
        if (hyf2 || c->max_mhz == 80) {
            bool winbond = c->config == WINBOND_BUFFER;
            assert((clk & 15) == (winbond ? 11 : 7));
            assert((tcr & (BIT(11) | BIT(13) | BIT(15))) == (hyf2 ? BIT(11) : 0));
        }
        assert(cfg == (ECC_ENABLE | c->config));
        unsigned end = nand_capacity(), last = end - BLOCK_SIZE;
        assert(nand_good(last) == 1 && !nand_erase(last) && row == last / PAGE_SIZE);
        assert(!nand_program(end - PAGE_SIZE, page) && row == end / PAGE_SIZE - 1);
        assert(!falcon_nand_read(last, BLOCK_SIZE, BLOCK_SIZE - 1, page, 1));
        assert(row == end / PAGE_SIZE - 1 && page[0] == 0xff);
        assert(nand_good(end) == NAND_RANGE && nand_erase(end) == NAND_RANGE);
        assert(nand_program(end, page) == NAND_RANGE);
        assert(falcon_nand_read(end, BLOCK_SIZE, 0, page, 1) == NAND_RANGE);
    }
    assert(!init(0xc2, 0x12, 0xff) && nand_capacity() == 128U << 20);
    assert((clk & 15) == 5 && (tcr & BIT(11)) && nand_linux_max_hz() == 100000000);
    status = 0x30;
    assert(falcon_nand_read(0, BLOCK_SIZE, 0, page, 1) == NAND_ECC);
    assert(nand_read_page() == 0);
    assert(falcon_nand_read(BLOCK_SIZE, BLOCK_SIZE, PAGE_SIZE * 7, page, 1) == NAND_ECC);
    assert(nand_read_page() == PAGES_PER_BLOCK + 7);
    assert(!init(0xc2, 0x22, 0));
    assert(nand_good(BLOCK_SIZE) == 1 && column == 0x1800);
    assert(!nand_program(BLOCK_SIZE, page) && column == 0x1000);
    assert(!nand_program(2 * BLOCK_SIZE, page) && !column);
    assert(!init(0xef, 0xaa, 0x21) && cfg == 0x18 && (clk & 15) == 11);
    assert(!init(0xef, 0xaa, 0x23) && nand_capacity() == 512U << 20);
    assert(!init(0xc9, 0x52, 0xc9) && nand_capacity() == 256U << 20);
    assert(cfg == 0x11 && nand_linux_max_hz() == 75000000 && (clk & 15) == 7);
    assert((tcr & (BIT(11) | BIT(13) | BIT(15))) == BIT(11));
    status = 0x30;
    assert(!falcon_nand_read(0, BLOCK_SIZE, 0, page, 1));
    status = 0x20;
    assert(falcon_nand_read(0, BLOCK_SIZE, 0, page, 1) == NAND_ECC);
    bad_marker = true;
    assert(!nand_good(128U << 20) && cfg == 0x11);
    bad_marker = false;
    assert(!nand_good(128U << 20) && nand_good(0) == 1);
    fail_fast = true;
    assert(!init(0xc9, 0x52, 0) && clk == BIT(31) && (tcr & BIT(13)));
    assert(nand_linux_max_hz() == PROBE_HZ && nand_good(128U << 20) == 1);
    fail_fast = false;
    fail_config = true;
    assert(init(0xc9, 0x52, 0) == NAND_CONFIG && !nand_capacity());
    assert(init(0xef, 0xaa, 0x20) == NAND_ID && !falcon_nand_model());
    assert(init(0xc2, 0x26, 0x02) == NAND_ID);
    assert(init(0xff, 0xff, 0xff) == NAND_ID && !nand_linux_max_hz());
    puts("SPI NAND identification, clocks, ECC, planes, bad blocks and capacity passed");
}
