/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <errno.h>
#include <libfdt.h>
#include <zlib.h>
#include "recovery/platform.h"
#include "maintenance.h"
#include "payload.h"
#include "sha256.h"

#define FIT_RAM ((u8 *)0x41000000UL)
#define FIT_MAX (4u << 20)
#define UBOOT_ADDR 0x42e00000UL
#define MSTM_ADDR ((u8 *)0x40100000UL)
#define FEL_FIT_INFO ((const struct fit_info *)0x40102100UL)
#define SPI(r) (0x04025000UL + (r))
#define OTA_MAGIC 0x31555042u
#define TICKS_PER_MS 24000UL

struct fit_info {
    u32 size;
    u8 digest[32];
};

struct frame {
    u32 magic, op, session, seq, offset, length, arg, status;
    u8 data[2016];
    u32 crc;
};
_Static_assert(sizeof(struct frame) == 2052, "BMC SPI frame size");

enum { IDLE = 0, HELLO = 1, ACK = 3, ERROR = 4, BEGIN = 10, DATA, END, ABORT };
/* SPI transactions begin after DDR training. The frames start beyond even a full FIT. */
struct spi_frames {
    struct frame outgoing, incoming;
};
#define OTA_FRAMES ((struct spi_frames *)(FIT_RAM + FIT_MAX))
#define tx (OTA_FRAMES->outgoing)
#define rx (OTA_FRAMES->incoming)

static bool prop_is(int node, const char *name, const char *expected)
{
    int len;
    const char *val = fdt_getprop(FIT_RAM, node, name, &len);
    return val && len == (int)strlen(expected) + 1 && !memcmp(val, expected, len);
}

static bool addr_is(int node, const char *name, u32 expected)
{
    int len;
    const fdt32_t *p = fdt_getprop(FIT_RAM, node, name, &len);
    if (p && len == 8 && !fdt32_ld(p)) {
        p++;
        len = 4;
    }
    return p && len == 4 && fdt32_ld(p) == expected;
}

static int stage_fit(const struct fit_info *info, ulong *dtb)
{
    u8 digest[32];
    if (info->size < sizeof(struct fdt_header) || info->size > FIT_MAX)
        return -EFBIG;
    sha256(FIT_RAM, info->size, digest);
    if (memcmp(digest, info->digest, sizeof(digest)) ||
        fdt_check_full(FIT_RAM, info->size) || fdt_totalsize(FIT_RAM) != info->size)
        return -EBADMSG;

    int conf = fdt_path_offset(FIT_RAM, "/configurations/conf-1");
    int sbi = fdt_path_offset(FIT_RAM, "/images/opensbi");
    int uboot = fdt_path_offset(FIT_RAM, "/images/uboot");
    int tree = fdt_path_offset(FIT_RAM, "/images/fdt-1");
    if (conf < 0 || sbi < 0 || uboot < 0 || tree < 0 ||
        !prop_is(conf, "firmware", "opensbi") || !prop_is(conf, "loadables", "uboot") ||
        !prop_is(conf, "fdt", "fdt-1") || !prop_is(sbi, "os", "opensbi") ||
        !prop_is(sbi, "type", "firmware") || !prop_is(uboot, "os", "U-Boot") ||
        !prop_is(uboot, "type", "standalone") || !prop_is(tree, "type", "flat_dt") ||
        !prop_is(sbi, "compression", "none") || !prop_is(uboot, "compression", "none") ||
        !prop_is(tree, "compression", "none") ||
        !addr_is(sbi, "load", FALCON_SBI_ADDR) || !addr_is(sbi, "entry", FALCON_SBI_ADDR) ||
        !addr_is(uboot, "load", UBOOT_ADDR))
        return -ENOEXEC;

    int ns, nu, nd;
    const void *s = fdt_getprop(FIT_RAM, sbi, "data", &ns);
    const void *u = fdt_getprop(FIT_RAM, uboot, "data", &nu);
    const void *d = fdt_getprop(FIT_RAM, tree, "data", &nd);
    if (!s || !u || !d || ns <= 0 || (unsigned)ns >= (1u << 20) ||
        nu <= 0 || (nu & 7) || nd < (int)sizeof(struct fdt_header))
        return -ENOEXEC;
    /* OF_SEPARATE finds its DTB immediately after u-boot-nodtb. OpenSBI must
     * fix up that same writable copy before transferring control to U-Boot. */
    *dtb = UBOOT_ADDR + nu;
    memcpy((void *)*dtb, d, nd);
    if (fdt_check_full((void *)*dtb, nd))
        return -EBADMSG;
    memcpy((void *)FALCON_SBI_ADDR, s, ns);
    memcpy((void *)UBOOT_ADDR, u, nu);
    return 0;
}

void falcon_maintenance_fel(void)
{
    ulong dtb;
    int rc = stage_fit(FEL_FIT_INFO, &dtb);
    if (rc || memcmp(MSTM_ADDR, "Mostima_", 8))
        falcon_fail("fel-maintenance", rc ? rc : -EINVAL);
    falcon_boot_sbi(UBOOT_ADDR, dtb);
}

static int spi_init(void)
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

static int spi_transfer(const u8 *out, u8 *in)
{
    unsigned sent = 0, got = 0;
    udelay(200);
    writel(BIT(31) | BIT(15), SPI(0x18));
    writel(~0U, SPI(0x14));
    writel(sizeof(tx), SPI(0x30));
    writel(sizeof(tx), SPI(0x34));
    writel(sizeof(tx), SPI(0x38));
    while (sent < 64)
        *(volatile u8 *)SPI(0x200) = out[sent++];
    writel((readl(SPI(8)) & ~BIT(7)) | BIT(31), SPI(8));
    u64 deadline = counter_ticks() + 100 * TICKS_PER_MS;
    while (got < sizeof(rx)) {
        u32 fsr = readl(SPI(0x1c));
        unsigned ready = fsr & 0x7f, space = 64 - ((fsr >> 16) & 0x7f);
        while (ready-- && got < sizeof(rx))
            in[got++] = *(volatile u8 *)SPI(0x300);
        while (space-- && sent < sizeof(tx))
            *(volatile u8 *)SPI(0x200) = out[sent++];
        if (counter_ticks() >= deadline)
            break;
    }
    u32 value;
    int rc = readl_poll_timeout(SPI(8), value, !(value & BIT(31)), 10000);
    setbits_le32(SPI(8), BIT(7));
    if (got != sizeof(rx) || rc)
        return -ETIMEDOUT;
    return 0;
}

static int exchange(void)
{
    tx.magic = OTA_MAGIC;
    tx.crc = crc32(0, (const u8 *)&tx, offsetof(struct frame, crc));
    int rc = spi_transfer((const u8 *)&tx, (u8 *)&rx);
    if (rc)
        return rc;
    if (rx.magic != OTA_MAGIC || rx.length > sizeof(rx.data) ||
        rx.crc != crc32(0, (const u8 *)&rx, offsetof(struct frame, crc)))
        return -EBADMSG;
    return 0;
}

static bool valid_idle(void)
{
    return rx.op == IDLE && rx.arg <= 1 && !rx.length && !rx.session &&
           !rx.seq && !rx.offset && !rx.status;
}

#define RUNTIME_MAGIC 0x31434d42u

struct runtime_frame {
    u32 magic, version, seq, op, epoch, result_or_length;
    u32 reserved[18];
    char data[1952];
    u32 crc;
};
_Static_assert(sizeof(struct runtime_frame) == sizeof(struct frame), "runtime frame size");

static int runtime_frame_request(u32 seq, u32 *epoch, const char *command, const char *expected, unsigned offset)
{
    struct runtime_frame *request = (void *)(FIT_RAM + FIT_MAX);
    struct runtime_frame *reply = request + 1;
    unsigned op = command ? 4 : offset ? 8 : 1;
    memset(request, 0, sizeof(*request));
    request->magic = RUNTIME_MAGIC;
    request->version = 1;
    request->seq = seq;
    request->op = op;
    if (op == 8) {
        request->epoch = *epoch;
        request->result_or_length = offset - 1;
    } else if (command) {
        request->epoch = *epoch;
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
    return runtime_frame_request(seq, epoch, command, expected, 0);
}

int falcon_touch_fetch(uint8_t *image, unsigned size)
{
    struct runtime_frame *reply = (void *)(FIT_RAM + FIT_MAX + sizeof(struct runtime_frame));
    u32 seq = ((u32)counter_ticks() & 0x7fffffffu) + 1, epoch = 0;
    if (runtime_request(seq++, &epoch, NULL, NULL))
        return -EIO;
    for (unsigned pos = 0; pos < size;) {
        if (runtime_frame_request(seq++, &epoch, NULL, NULL, pos + 1))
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

int falcon_ota_boot(void)
{
    struct fit_info fit = {0};
    u32 session = 0, seq = 0, consumed = 0, last_crc = 0;
    ulong dtb = 0;
    bool pending = false;
    int rc = spi_init();
    if (rc)
        return rc;
    memset(OTA_FRAMES, 0, sizeof(*OTA_FRAMES));
    tx.op = HELLO;
    tx.arg = 1;
    u64 deadline = counter_ticks() + 500 * TICKS_PER_MS;
    while (counter_ticks() < deadline) {
        if (exchange())
            continue;
        if (valid_idle()) {
            if (!pending && !rx.arg)
                return 0;
            if (!pending) {
                pending = true;
                deadline = counter_ticks() + 120000 * TICKS_PER_MS;
            }
            continue;
        }
        rc = -EINVAL;
        if (rx.op == ABORT) {
            rc = -ECANCELED;
            break;
        }
        if (session && session == rx.session && seq == rx.seq && rx.crc == last_crc)
            continue;
        if (!session && rx.op == BEGIN && rx.session && rx.seq == 1 &&
            !rx.offset && rx.length == 40) {
            u32 target;
            memcpy(&fit.size, rx.data, 4);
            memcpy(&target, rx.data + 4, 4);
            memcpy(fit.digest, rx.data + 8, 32);
            if (target != 4 || fit.size < sizeof(struct fdt_header) || fit.size > FIT_MAX)
                break;
            session = rx.session;
        } else if (!session || session != rx.session || rx.seq != seq + 1 ||
                   consumed != rx.offset) {
            break;
        } else if (rx.op == DATA && rx.length && rx.length <= fit.size - consumed) {
            memcpy(FIT_RAM + consumed, rx.data, rx.length);
            consumed += rx.length;
        } else if (rx.op == END && !rx.length && consumed == fit.size) {
            rc = stage_fit(&fit, &dtb);
            if (rc)
                break;
        } else {
            break;
        }
        pending = true;
        last_crc = rx.crc;
        seq = rx.seq;
        tx.op = ACK;
        tx.arg = 0;
        tx.session = session;
        tx.seq = seq;
        tx.offset = consumed;
        deadline = counter_ticks() + 120000 * TICKS_PER_MS;
        if (rx.op == END) {
            /* The BMC must consume the final ACK before U-Boot claims stage 2. */
            do {
                if (!exchange() && valid_idle()) {
                    memset(MSTM_ADDR, 0, 8);
                    falcon_boot_sbi(UBOOT_ADDR, dtb);
                }
            } while (counter_ticks() < deadline);
        }
        rc = -ETIMEDOUT;
    }
    if (counter_ticks() >= deadline)
        rc = -ETIMEDOUT;
    tx.op = ERROR;
    tx.status = -rc;
    tx.session = rx.session ? rx.session : session;
    tx.seq = rx.session ? rx.seq : seq;
    exchange();
    return rc;
}
