/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <errno.h>
#include <libfdt.h>
#include <zlib.h>
#include "recovery/platform.h"
#include "maintenance.h"
#include "payload.h"
#include "sha256.h"

#define SPI(r) (0x04025000UL + (r))
#define TICKS_PER_MS 24000UL
#define RUNTIME_RAM ((u8 *)0x41400000UL)

int falcon_spi_init(void)
{
    u32 value;
    clrsetbits_le32(0x02000060UL, 0x00ffff00, 0x00222200);
    writel(BIT(31), 0x02001940UL);
    clrbits_le32(0x0200196cUL, BIT(16));
    setbits_le32(0x0200196cUL, BIT(16) | BIT(0));
    writel(BIT(31) | BIT(7) | BIT(1) | BIT(0), SPI(4));
    if (readl_poll_timeout(SPI(4), value, !(value & BIT(31)), 10000))
        return -ETIMEDOUT;
    writel(BIT(7) | BIT(6) | BIT(2), SPI(8));
    writel(BIT(12) | 1, SPI(0x24));
    return 0;
}

int spi_bytes(const u8 *out, u8 *in, unsigned bytes)
{
    unsigned sent = 0, got = 0;

    writel(BIT(31) | BIT(15), SPI(0x18));
    writel(~0U, SPI(0x14));
    writel(bytes, SPI(0x30));
    writel(bytes, SPI(0x34));
    writel(bytes, SPI(0x38));
    while (sent < 64 && sent < bytes)
        *(volatile u8 *)SPI(0x200) = out[sent++];
    writel((readl(SPI(8)) & ~BIT(7)) | BIT(31), SPI(8));
    u64 deadline = counter_ticks() + 100 * TICKS_PER_MS;
    while (got < bytes) {
        u32 fsr = readl(SPI(0x1c));
        unsigned ready = fsr & 0x7f, space = 64 - ((fsr >> 16) & 0x7f);
        while (ready-- && got < bytes)
            in[got++] = *(volatile u8 *)SPI(0x300);
        while (space-- && sent < bytes)
            *(volatile u8 *)SPI(0x200) = out[sent++];
        if (counter_ticks() >= deadline)
            break;
    }
    u32 value;
    int rc = readl_poll_timeout(SPI(8), value, !(value & BIT(31)), 10000);
    setbits_le32(SPI(8), BIT(7));
    if (got != bytes || rc)
        return -ETIMEDOUT;
    return 0;
}

static int spi_transfer(const u8 *out, u8 *in)
{
    udelay(200);
    return spi_bytes(out, in, 2052);
}

#define RUNTIME_MAGIC 0x31434d42u
#define BMC_OP_CHARGE_DONE 9u

struct runtime_frame {
    u32 magic, version, seq, op, epoch, result_or_length;
    u32 reserved[18];
    char data[1952];
    u32 crc;
};
_Static_assert(sizeof(struct runtime_frame) == 2052, "runtime frame size");

static int runtime_frame_request(u32 seq, u32 *epoch, const char *command, const char *expected,
                                 unsigned op, unsigned arg)
{
    struct runtime_frame *request = (void *)(RUNTIME_RAM);
    struct runtime_frame *reply = request + 1;
    memset(request, 0, sizeof(*request));
    request->magic = RUNTIME_MAGIC;
    request->version = 1;
    request->seq = seq;
    request->op = op;
    request->epoch = op == 1 ? arg : *epoch;
    if (op == 8) {
        request->result_or_length = arg;
    } else if (command) {
        request->result_or_length = strlen(command);
        memcpy(request->data, command, request->result_or_length);
    }
    request->crc = crc32(0, (const u8 *)request, offsetof(struct runtime_frame, crc));
    if (spi_transfer((const u8 *)request, (u8 *)reply))
        return -EIO;
    memset(request, 0, sizeof(*request));
    u64 deadline = counter_ticks() + 90 * TICKS_PER_MS;
    do {
        if (spi_transfer((const u8 *)request, (u8 *)reply))
            continue;
        if (reply->magic != RUNTIME_MAGIC || reply->version != 1 || reply->seq != seq ||
            reply->op != (op | 0x80000000u) ||
            reply->crc != crc32(0, (const u8 *)reply, offsetof(struct runtime_frame, crc)))
            continue;
        if (!reply->epoch || (op != 1 && reply->epoch != *epoch) || reply->result_or_length ||
            (expected && memcmp(reply->data, expected, strlen(expected) + 1)))
            return -EPROTO;
        *epoch = reply->epoch;
        return 0;
    } while (counter_ticks() < deadline);
    return -ETIMEDOUT;
}

static int runtime_request(u32 seq, u32 *epoch, const char *command, const char *expected)
{
    return runtime_frame_request(seq, epoch, command, expected, command ? 4 : 1, 0);
}

bool ChargeSample(unsigned *flags, unsigned *percent)
{
    const struct runtime_frame *reply = (void *)(RUNTIME_RAM + sizeof(struct runtime_frame));
    u32 epoch, seq = ((u32)counter_ticks() & 0x7fffffffu) + 1;
    /* GET with CHRG hint keeps the startup watchdog alive, without arming
     * READY before touch firmware fetch and UART negotiation. */
    if (runtime_frame_request(seq, &epoch, NULL, NULL, 1, 0x47524843u))
        return false;
    *flags = reply->reserved[1];
    *percent = reply->reserved[3];
    return true;
}

void ChargeDone(void)
{
    u32 epoch, seq = ((u32)counter_ticks() & 0x7fffffffu) + 1;
    if (runtime_request(seq++, &epoch, NULL, NULL))
        return;

    /* Even a lost ACK can mean power is about to drop. Keep retries bound to
     * this epoch and never resume Linux once CHARGE_DONE has gone out. */
    for (;;) {
        runtime_frame_request(seq++, &epoch, NULL, NULL, BMC_OP_CHARGE_DONE, 0);
        mdelay(400);
    }
}

int falcon_touch_fetch(uint8_t *image, unsigned size)
{
    struct runtime_frame *reply = (void *)(RUNTIME_RAM + sizeof(struct runtime_frame));
    u32 seq = ((u32)counter_ticks() & 0x7fffffffu) + 1, epoch = 0;
    if (runtime_request(seq++, &epoch, NULL, NULL))
        return -EIO;
    for (unsigned pos = 0; pos < size;) {
        if (runtime_frame_request(seq++, &epoch, NULL, NULL, 8, pos))
            return -EIO;
        unsigned n = reply->reserved[5];
        if (!n || n > sizeof(reply->data) || n > size - pos)
            return -EBADMSG;
        memcpy(image + pos, reply->data, n);
        pos += n;
    }
    return 0;
}

int falcon_report_boot_screen(bool lit)
{
    u32 seq = ((u32)counter_ticks() & 0x7fffffffu) + 1, epoch = 0;
    int rc = runtime_request(seq++, &epoch, NULL, NULL);
    if (rc)
        return rc;
    return runtime_request(seq, &epoch, lit ? "boot-screen-lit" : "boot-screen-unavailable", NULL);
}

int falcon_fast_uart(void)
{
    u32 seq = ((u32)counter_ticks() & 0x7fffffffu) + 1, epoch = 0;
    if (runtime_request(seq++, &epoch, NULL, NULL) ||
        runtime_request(seq++, &epoch, "boot-uart-probe", "500000"))
        return 0;
    if (!runtime_request(seq++, &epoch, "boot-uart-fast", "500000") &&
        !runtime_request(seq++, &epoch, "boot-uart-keep", "500000"))
        return 1;
    /* A lost KEEP reply can leave the other UART committed to the fast rate. */
    for (unsigned retry = 0; retry < 2; ++retry)
        if (!runtime_request(seq++, &epoch, "boot-uart-default", "115200"))
            return 0;
    return -EIO;
}
