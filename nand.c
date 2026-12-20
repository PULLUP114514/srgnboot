/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "recovery/platform.h"
#include "nand.h"

#define PD_BASE          0x02000090UL
#define PD_CFG1          (PD_BASE + 0x04)
#define PD_DRV1          (PD_BASE + 0x18)
#define PD_PULL0         (PD_BASE + 0x24)
#define PLL_PERIPH0      0x02001020UL
#define SPI1_CLK         0x02001944UL
#define SPI_BGR          0x0200196cUL

#define SPI1             0x04026000UL
#define GCR              (SPI1 + 0x04)
#define TCR              (SPI1 + 0x08)
#define IER              (SPI1 + 0x10)
#define FCR              (SPI1 + 0x18)
#define FSR              (SPI1 + 0x1c)
#define CCR              (SPI1 + 0x24)
#define MBC              (SPI1 + 0x30)
#define MTC              (SPI1 + 0x34)
#define BCC              (SPI1 + 0x38)
#ifndef TXD
#define TXD              (*(volatile u8 *)(SPI1 + 0x200))
#define RXD              (*(volatile u8 *)(SPI1 + 0x300))
#endif

#define CS_HIGH          BIT(7)
#define EXCHANGE         BIT(31)
#define QUAD_DATA        BIT(29)
#define FIFO_RESET       (BIT(15) | BIT(31))
#define PAGE_SIZE        2048U
#define PAGES_PER_BLOCK  64U
#define BLOCK_SIZE       (PAGE_SIZE * PAGES_PER_BLOCK)
#define MAX_BLOCKS       4096U
#define CFG              0xb0
#define STATUS           0xc0
#define ECC_ENABLE       BIT(4)
#define QUAD_ENABLE      BIT(0)
#define WINBOND_BUFFER   BIT(3)
#define ECC_11_CORRECTED BIT(0)
#define PLANE_SELECT     BIT(1)
#define ONE_CYCLE_75MHZ  BIT(2)
#define PROBE_HZ         24000000U

struct nand_chip {
    const char *model;
    u16 blocks;
    u8 max_mhz, config, flags, id_len, id[3];
};

/* All entries use 2 KiB pages, 64 pages per block and one target.
 * The byte after 9Fh is either address zero or a dummy byte. */
#define CHIP(name, mib, mhz, cfg, flags, ...) \
    {#name " " #mib " MiB", ((mib) << 20) / BLOCK_SIZE, mhz, cfg, flags, \
     sizeof((u8[]){__VA_ARGS__}), {__VA_ARGS__}}

static const struct nand_chip chips[] = {
    CHIP(MX35LF1GE4AB, 128, 100, QUAD_ENABLE, 0, 0xc2, 0x12),
    CHIP(MX35LF2GE4AB, 256, 100, QUAD_ENABLE, PLANE_SELECT, 0xc2, 0x22),
    CHIP(MX35LF2GE4AD, 256, 80, QUAD_ENABLE, 0, 0xc2, 0x26, 0x03),
    CHIP(W25N01GV, 128, 100, WINBOND_BUFFER, 0, 0xef, 0xaa, 0x21),
    CHIP(W25N01KV, 128, 80, WINBOND_BUFFER, ECC_11_CORRECTED, 0xef, 0xae, 0x21),
    CHIP(W25N02KV, 256, 80, WINBOND_BUFFER, ECC_11_CORRECTED, 0xef, 0xaa, 0x22),
    CHIP(W25N04KV, 512, 80, WINBOND_BUFFER, ECC_11_CORRECTED, 0xef, 0xaa, 0x23),
    CHIP(HYF1GQ4UDACAE, 128, 80, QUAD_ENABLE, ECC_11_CORRECTED, 0xc9, 0x21),
    CHIP(HYF2GQ4U, 256, 75, QUAD_ENABLE, ECC_11_CORRECTED | ONE_CYCLE_75MHZ, 0xc9, 0x52),
    CHIP(GD5F1GQ4xA, 128, 50, QUAD_ENABLE, ECC_11_CORRECTED, 0xc8, 0xf1),
    CHIP(GD5F2GQ4xA, 256, 50, QUAD_ENABLE, ECC_11_CORRECTED, 0xc8, 0xf2),
    CHIP(GD5F4GQ4xA, 512, 50, QUAD_ENABLE, ECC_11_CORRECTED, 0xc8, 0xf4),
    CHIP(GD5F1GQ4UExxG, 128, 80, QUAD_ENABLE, ECC_11_CORRECTED, 0xc8, 0xd1),
    CHIP(GD5F2GQ4UExxG, 256, 80, QUAD_ENABLE, ECC_11_CORRECTED, 0xc8, 0xd2),
    CHIP(GD5F1GQ5UExxG, 128, 80, QUAD_ENABLE, 0, 0xc8, 0x51),
    CHIP(GD5F2GQ5UExxG, 256, 80, QUAD_ENABLE, 0, 0xc8, 0x52),
    CHIP(XT26G01A, 128, 50, QUAD_ENABLE, ECC_11_CORRECTED, 0x0b, 0xe1),
    CHIP(XT26G02A, 256, 50, QUAD_ENABLE, ECC_11_CORRECTED, 0x0b, 0xe2),
    CHIP(F35SQA001G, 128, 80, QUAD_ENABLE, 0, 0xcd, 0x71, 0x71),
    CHIP(F35SQA002G, 256, 80, QUAD_ENABLE, 0, 0xcd, 0x72, 0x72),
};

enum {
    NAND_TIMEOUT = -1,
    NAND_ID = -2,
    NAND_CONFIG = -3,
    NAND_ECC = -4,
    NAND_RANGE = -5,
    NAND_FIFO = -6,
};

static u32 tcr;
static u8 nand_config;
static const struct nand_chip *chip;
static unsigned linux_max_hz;
static u32 checked_blocks[MAX_BLOCKS / 32], bad_blocks[MAX_BLOCKS / 32];

static int burst(const u8 *tx, u8 *rx, unsigned count, bool quad)
{
    writel(count, MBC);
    writel(tx ? count : 0, MTC);
    writel(quad ? QUAD_DATA : (tx ? count : 0), BCC);
    if (tx)
        for (unsigned i = 0; i < count; ++i)
            TXD = tx[i];
    mmio_fence();
    writel(tcr | EXCHANGE, TCR);

    u32 value;
    if (readl_poll_timeout(TCR, value, !(value & EXCHANGE), 2000))
        return NAND_TIMEOUT;
    if (rx) {
        if ((readl(FSR) & 0xff) != count)
            return NAND_FIFO;
        for (unsigned i = 0; i < count; ++i)
            rx[i] = RXD;
        mmio_fence();
    }
    return 0;
}

static int transaction(const u8 *command, unsigned length, u8 *dst,
                       unsigned size, bool quad)
{
    /* Manual CS preserves the cache-read column across controller bursts. */
    writel(tcr, TCR);
    int rc = burst(command, NULL, length, false);
    while (!rc && size) {
        unsigned count = min(size, 63U);
        rc = burst(NULL, dst, count, quad);
        dst += count;
        size -= count;
    }
    writel(tcr | CS_HIGH, TCR);
    return rc;
}

static int feature(u8 address, u8 *value)
{
    const u8 command[] = {0x0f, address};
    return transaction(command, sizeof(command), value, 1, false);
}

static int wait_ready(u8 *status)
{
    u64 start = counter_ticks();
    do {
        int rc = feature(STATUS, status);
        if (rc || !(*status & BIT(0)))
            return rc;
    } while (counter_ticks() - start < 24U * 10000U);
    return NAND_TIMEOUT;
}

static int set_config(u8 value)
{
    const u8 command[] = {0x1f, CFG, value};
    return transaction(command, sizeof(command), NULL, 0, false);
}

static void set_spi_speed(unsigned clock, unsigned hz, unsigned flags)
{
    clrbits_le32(SPI1_CLK, BIT(31));
    writel(clock, SPI1_CLK);
    setbits_le32(SPI1_CLK, BIT(31));

    tcr = BIT(8) | BIT(6) | BIT(2);
    /* HYF2GQ4U needs an extra half-cycle of setup time on quad reads. */
    if (hz >= 80000000U || (hz == 75000000U && (flags & ONE_CYCLE_75MHZ)))
        tcr |= BIT(11);
    else if (hz <= 24000000U)
        tcr |= BIT(13);
    writel(tcr | CS_HIGH, TCR);
}

const char *falcon_nand_model(void)
{
    return chip ? chip->model : NULL;
}

unsigned nand_capacity(void)
{
    return chip ? chip->blocks * BLOCK_SIZE : 0;
}

unsigned nand_linux_max_hz(void)
{
    return linux_max_hz;
}

int nand_one_cycle_75mhz(void)
{
    return chip && (chip->flags & ONE_CYCLE_75MHZ);
}

static const struct nand_chip *identify(const u8 id[3])
{
    for (unsigned i = 0; i < sizeof(chips) / sizeof(chips[0]); ++i) {
        const struct nand_chip *c = &chips[i];
        if (c->id[0] == id[0] && c->id[1] == id[1] &&
            (c->id_len == 2 || c->id[2] == id[2]))
            return c;
    }
    return NULL;
}

static int probe(const struct nand_chip **found)
{
    const u8 read_id[] = {0x9f, 0};
    u8 id[3];
    int rc = transaction(read_id, sizeof(read_id), id, sizeof(id), false);
    if (rc)
        return rc;
    *found = identify(id);
    return *found ? 0 : NAND_ID;
}

static int check_chip(const struct nand_chip *expected)
{
    const struct nand_chip *found;
    u8 value;
    int rc = probe(&found);
    if (rc || (rc = feature(CFG, &value)))
        return rc;
    return found == expected && value == nand_config ? 0 : NAND_CONFIG;
}

int falcon_nand_init(void)
{
    chip = NULL;
    linux_max_hz = 0;
    /* Leave PD8/9 and the DSI lanes alone. PD10/14/15 need pull-ups. */
    clrsetbits_le32(PD_CFG1, 0xffffff00U, 0x44444400U);
    clrsetbits_le32(PD_DRV1, 0xffffff00U, 0x11111100U);
    clrsetbits_le32(PD_PULL0, 0xfff00000U, BIT(20) | BIT(28) | BIT(30));

    u32 pll = readl(PLL_PERIPH0);
    if (!(pll & BIT(28)))
        return NAND_CONFIG;
    unsigned n = ((pll >> 8) & 0xff) + 1;
    unsigned p0 = ((pll >> 16) & 7) + 1;
    unsigned m1 = ((pll >> 1) & 1) + 1;
    unsigned parent = 12000000U * n / p0 / m1;
    writel(BIT(31), SPI1_CLK);
    clrbits_le32(SPI_BGR, BIT(17));
    setbits_le32(SPI_BGR, BIT(17) | BIT(1));

    writel(BIT(31) | BIT(7) | BIT(1) | BIT(0), GCR);
    u32 value;
    if (readl_poll_timeout(GCR, value, !(value & BIT(31)), 2000))
        return NAND_TIMEOUT;
    writel(0, IER);
    writel(0, CCR);
    writel(FIFO_RESET, FCR);
    if (readl_poll_timeout(FCR, value, !(value & FIFO_RESET), 2000))
        return NAND_TIMEOUT;
    /* Discard the TX echo; receive data starts in an empty FIFO. */
    set_spi_speed(0, PROBE_HZ, 0);

    const u8 reset[] = {0xff};
    const struct nand_chip *found;
    u8 status;
    int rc = transaction(reset, sizeof(reset), NULL, 0, false);
    if (rc)
        return rc;
    mdelay(2);
    if ((rc = wait_ready(&status)) || (rc = probe(&found)) ||
        (rc = feature(CFG, &nand_config)))
        return rc;
    nand_config |= ECC_ENABLE | found->config;
    if ((rc = set_config(nand_config)) || (rc = check_chip(found)))
        return rc;

    /* Keep the Winbond boot path at 50 MHz. Linux has its own SPI driver. */
    unsigned limit = found->max_mhz * 1000000U;
    unsigned boot_hz = found->config == WINBOND_BUFFER ? min(50000000U, limit) : limit;
    unsigned div = DIV_ROUND_UP(parent, boot_hz);
    if (div <= 16 && parent / div > PROBE_HZ) {
        set_spi_speed(BIT(24) | (div - 1), parent / div, found->flags);
        if (check_chip(found)) {
            set_spi_speed(0, PROBE_HZ, 0);
            if ((rc = check_chip(found)))
                return rc;
            limit = PROBE_HZ;
        }
    } else {
        limit = PROBE_HZ;
    }
    chip = found;
    linux_max_hz = limit;
    memset(checked_blocks, 0, sizeof(checked_blocks));
    memset(bad_blocks, 0, sizeof(bad_blocks));
    return 0;
}

static unsigned plane_bit(unsigned page)
{
    return (chip->flags & PLANE_SELECT) && (page / PAGES_PER_BLOCK & 1) ? BIT(12) : 0;
}

static int read_page(unsigned page, unsigned column, u8 *dst, unsigned count,
                     bool ecc)
{
    column |= plane_bit(page);
    const u8 page_read[] = {0x13, page >> 16, page >> 8, page};
    const u8 cache_read[] = {0x6b, column >> 8, column, 0xff};
    u8 status;
    int rc = transaction(page_read, sizeof(page_read), NULL, 0, false);
    if (rc || (rc = wait_ready(&status)))
        return rc;
    if (ecc && (status & BIT(5)) &&
        (!(status & BIT(4)) || !(chip->flags & ECC_11_CORRECTED)))
        return NAND_ECC;
    return transaction(cache_read, sizeof(cache_read), dst, count, true);
}

static int block_is_bad(unsigned block, bool *bad)
{
    u32 mask = 1U << (block % 32);
    unsigned word = block / 32;
    if (!(checked_blocks[word] & mask)) {
        /* DFU/MTD writes use the first two raw spare bytes of page zero. */
        u8 marker[2];
        int rc = set_config(nand_config & ~ECC_ENABLE);
        if (rc)
            return rc;
        rc = read_page(block * PAGES_PER_BLOCK, PAGE_SIZE, marker,
                       sizeof(marker), false);
        int restore = set_config(nand_config);
        if (rc || restore)
            return rc ? rc : restore;
        if (marker[0] != 0xff || marker[1] != 0xff)
            bad_blocks[word] |= mask;
        checked_blocks[word] |= mask;
    }
    *bad = (bad_blocks[word] & mask) != 0;
    return 0;
}

static unsigned last_page;

unsigned nand_read_page(void)
{
    return last_page;
}

int falcon_nand_read(unsigned base, unsigned span, unsigned logical,
                     void *dst, unsigned size)
{
    unsigned capacity = nand_capacity();
    last_page = ~0U;
    if ((base % BLOCK_SIZE) || (span % BLOCK_SIZE) ||
        base > capacity || span > capacity - base || logical > span ||
        size > span - logical || (!dst && size))
        return NAND_RANGE;
    u8 *out = dst;
    for (unsigned phys = base; size && phys < base + span; phys += BLOCK_SIZE) {
        bool bad;
        last_page = phys / PAGE_SIZE;
        int rc = block_is_bad(phys / BLOCK_SIZE, &bad);
        if (rc)
            return rc;
        if (bad)
            continue;
        if (logical >= BLOCK_SIZE) {
            logical -= BLOCK_SIZE;
            continue;
        }
        while (size && logical < BLOCK_SIZE) {
            unsigned col = logical % PAGE_SIZE;
            unsigned count = min(PAGE_SIZE - col, size);
            last_page = (phys + logical) / PAGE_SIZE;
            rc = read_page(last_page, col, out, count, true);
            if (rc)
                return rc;
            logical += count;
            out += count;
            size -= count;
        }
        logical = 0;
    }
    if (size) last_page = ~0U;
    return size ? NAND_RANGE : 0;
}

#ifdef SRGNBOOT_PACKED
int nand_unlock(void)
{
    const u8 cmd[] = {0x1f, 0xa0, 0};
    u8 value;
    if (transaction(cmd, sizeof(cmd), NULL, 0, false) || feature(0xa0, &value) || value)
        return NAND_CONFIG;
    return 0;
}

int nand_good(unsigned offset)
{
    bool bad;
    if (offset >= nand_capacity() || offset % BLOCK_SIZE)
        return NAND_RANGE;
    int rc = block_is_bad(offset / BLOCK_SIZE, &bad);
    return rc ? rc : !bad;
}

static int write_enable(void)
{
    const u8 cmd = 6;
    u8 status;
    if (transaction(&cmd, 1, NULL, 0, false) || feature(STATUS, &status) || !(status & BIT(1)))
        return NAND_CONFIG;
    return 0;
}

static int execute(u8 opcode, unsigned page, unsigned fail)
{
    const u8 cmd[] = {opcode, page >> 16, page >> 8, page};
    u8 status;
    int rc = transaction(cmd, sizeof(cmd), NULL, 0, false);
    if (rc || (rc = wait_ready(&status)))
        return rc;
    return status & fail ? NAND_CONFIG : 0;
}

int nand_erase(unsigned offset)
{
    if (offset >= nand_capacity() || offset % BLOCK_SIZE)
        return NAND_RANGE;
    int rc = write_enable();
    if (rc)
        return rc;
    checked_blocks[offset / BLOCK_SIZE / 32] &= ~BIT(offset / BLOCK_SIZE % 32);
    bad_blocks[offset / BLOCK_SIZE / 32] &= ~BIT(offset / BLOCK_SIZE % 32);
    return execute(0xd8, offset / PAGE_SIZE, BIT(2));
}

int nand_program(unsigned offset, const u8 *data)
{
    if (offset >= nand_capacity() || offset % PAGE_SIZE)
        return NAND_RANGE;
    int rc = write_enable();
    if (rc)
        return rc;
    const u8 cmd[] = {2, plane_bit(offset / PAGE_SIZE) >> 8, 0};
    writel(tcr, TCR);
    rc = burst(cmd, NULL, sizeof(cmd), false);
    for (unsigned i = 0; !rc && i < PAGE_SIZE; i += 64)
        rc = burst(data + i, NULL, 64, false);
    writel(tcr | CS_HIGH, TCR);
    if (rc)
        return rc;
    return execute(0x10, offset / PAGE_SIZE, BIT(3));
}
#endif
