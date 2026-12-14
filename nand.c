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
#define TXD              (*(volatile u8 *)(SPI1 + 0x200))
#define RXD              (*(volatile u8 *)(SPI1 + 0x300))

#define CS_HIGH          BIT(7)
#define EXCHANGE         BIT(31)
#define QUAD_DATA        BIT(29)
#define FIFO_RESET       (BIT(15) | BIT(31))
#define PAGE_SIZE        2048U
#define PAGES_PER_BLOCK  64U
#define BLOCK_SIZE       (PAGE_SIZE * PAGES_PER_BLOCK)
#define BLOCK_COUNT      1024U
#define CFG              0xb0
#define STATUS           0xc0
#define ECC_ENABLE       BIT(4)
#define QUAD_ENABLE      BIT(0)
#define WINBOND_BUFFER   BIT(3)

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
static const char *nand_model;
static u32 checked_blocks[BLOCK_COUNT / 32], bad_blocks[BLOCK_COUNT / 32];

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

static void set_spi_speed(unsigned parent, unsigned div)
{
    clrbits_le32(SPI1_CLK, BIT(31));
    writel(BIT(24) | (div - 1), SPI1_CLK);
    setbits_le32(SPI1_CLK, BIT(31));

    unsigned hz = parent / div;
    tcr = BIT(8) | BIT(6) | BIT(2);
    if (hz >= 80000000U)
        tcr |= BIT(11);
    else if (hz <= 24000000U)
        tcr |= BIT(13);
    writel(tcr | CS_HIGH, TCR);
}

const char *falcon_nand_model(void)
{
    return nand_model;
}

int falcon_nand_init(void)
{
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
    unsigned div = DIV_ROUND_UP(parent, 50000000U);
    if (!div || div > 16)
        return NAND_CONFIG;
    writel(BIT(24) | (div - 1), SPI1_CLK);
    setbits_le32(SPI1_CLK, BIT(31));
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
    set_spi_speed(parent, div);

    const u8 reset[] = {0xff}, read_id[] = {0x9f, 0xff};
    u8 status, id[3], cfg_readback, read_config;
    int rc = transaction(reset, sizeof(reset), NULL, 0, false);
    if (rc)
        return rc;
    mdelay(2);
    if ((rc = wait_ready(&status)) ||
        (rc = transaction(read_id, sizeof(read_id), id, sizeof(id), false)))
        return rc;
    if (id[0] == 0xc2 && id[1] == 0x12) {
        nand_model = "MX35LF1GE4AB 128 MiB";
        read_config = QUAD_ENABLE;
        set_spi_speed(parent, DIV_ROUND_UP(parent, 100000000U));
    } else if (id[0] == 0xef && id[1] == 0xaa && id[2] == 0x21) {
        nand_model = "W25N01GV 128 MiB";
        read_config = WINBOND_BUFFER;
    } else {
        return NAND_ID;
    }
    if ((rc = feature(CFG, &nand_config)))
        return rc;
    nand_config |= ECC_ENABLE | read_config;
    if ((rc = set_config(nand_config)) || (rc = feature(CFG, &cfg_readback)))
        return rc;
    memset(checked_blocks, 0, sizeof(checked_blocks));
    memset(bad_blocks, 0, sizeof(bad_blocks));
    return cfg_readback == nand_config ? 0 : NAND_CONFIG;
}

static int read_page(unsigned page, unsigned column, u8 *dst, unsigned count,
                     bool ecc)
{
    const u8 page_read[] = {0x13, page >> 16, page >> 8, page};
    const u8 cache_read[] = {0x6b, column >> 8, column, 0xff};
    u8 status;
    int rc = transaction(page_read, sizeof(page_read), NULL, 0, false);
    if (rc || (rc = wait_ready(&status)))
        return rc;
    if (ecc && (status & BIT(5)))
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

int falcon_nand_read(unsigned base, unsigned span, unsigned logical,
                     void *dst, unsigned size)
{
    unsigned capacity = BLOCK_SIZE * BLOCK_COUNT;
    if ((base % BLOCK_SIZE) || (span % BLOCK_SIZE) ||
        base > capacity || span > capacity - base || logical > span ||
        size > span - logical || (!dst && size))
        return NAND_RANGE;
    u8 *out = dst;
    for (unsigned phys = base; size && phys < base + span; phys += BLOCK_SIZE) {
        bool bad;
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
            rc = read_page((phys + logical) / PAGE_SIZE, col, out, count, true);
            if (rc)
                return rc;
            logical += count;
            out += count;
            size -= count;
        }
        logical = 0;
    }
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
    if (offset >= BLOCK_COUNT * BLOCK_SIZE || offset % BLOCK_SIZE)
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
    if (offset >= BLOCK_COUNT * BLOCK_SIZE || offset % BLOCK_SIZE)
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
    if (offset >= BLOCK_COUNT * BLOCK_SIZE || offset % PAGE_SIZE)
        return NAND_RANGE;
    int rc = write_enable();
    if (rc)
        return rc;
    const u8 cmd[] = {2, 0, 0};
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
