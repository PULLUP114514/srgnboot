/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <errno.h>
#include <libfdt.h>
#include <zlib.h>
#include "flash.h"
#include "maintenance.h"
#include "nand.h"
#include "sha256.h"

const struct partition parts[6] = {
    [1] = {"boot", 0x140000, 10 << 20},
    [2] = {"rootfs", 0xb40000, 28 << 20},
    [3] = {"opensbi", 0x40000, 1 << 20},
    [5] = {"verify", 0, 32 << 20},
};

/* srgncity rootfs: one 24 MiB dynamic volume, 2 KiB EC and VID pages.
 * Linux UBI also reserves two layout blocks, one each for WL and EBA,
 * and two one-LEB fastmaps (CONFIG_MTD_UBI_FASTMAP, no pool reservation).
 * The on-wire image may omit most of the volume's unused logical blocks. */
#define ROOTFS_LEB (ERASE_BYTES - 4096u)
#define ROOTFS_PEBS (((24u << 20) + ROOTFS_LEB - 1) / ROOTFS_LEB + 2 + 1 + 1 + 2)

#define BUFFER ((u8 *)0x40800000UL)
#define READBACK ((u8 *)0x40900000UL)
static unsigned target, total, received, durable, offset, last;
static const struct partition *part;

static void show(int state)
{
    flash_progress(part->name, part->base, last, received, durable, total, state);
}

unsigned flash_durable(void)
{
    return durable;
}

int flash_begin(unsigned id, unsigned size)
{
    if (id >= 6 || !size || size > parts[id].size || (id == 2 && size % ERASE_BYTES))
        return -EINVAL;
    target = id;
    part = &parts[id];
    total = size;
    received = durable = 0;
    last = offset = part->base;
    show(0);
    if (id == 5)
        return 0;
    unsigned needed = size;
    if (id == 2 && needed < ROOTFS_PEBS * ERASE_BYTES)
        needed = ROOTFS_PEBS * ERASE_BYTES;
    unsigned space = 0;
    for (unsigned i = offset; i < offset + part->size && space < needed; i += ERASE_BYTES) {
        int good = nand_good(i);
        if (good < 0)
            return -EIO;
        if (good)
            space += ERASE_BYTES;
    }
    if (space < needed)
        return -ENOSPC;
    return nand_unlock() ? -EIO : 0;
}

static int flush(const u8 *data, unsigned bytes)
{
    while (offset < part->base + part->size) {
        unsigned addr = offset;
        offset += ERASE_BYTES;
        int good = nand_good(addr);
        if (good < 0)
            return -EIO;
        if (!good)
            continue;
        if (nand_erase(addr))
            return -EIO;
        if (!bytes)
            continue;
        for (unsigned i = 0; i < bytes; i += 2048) {
            unsigned j = 0;
            while (j < 2048 && data[i+j] == 0xff)
                ++j;
            if (j < 2048 && nand_program(addr + i, data + i))
                return -EIO;
        }
        if (falcon_nand_read(addr, ERASE_BYTES, 0, READBACK, bytes) || memcmp(data, READBACK, bytes))
            return -EIO;
        durable += bytes;
        last = addr + bytes - 1;
        show(0);
        return 0;
    }
    return bytes ? -ENOSPC : 0;
}

int flash_data(const u8 *src, unsigned size)
{
    if (!size || size > total - received)
        return -EINVAL;
    while (size) {
        unsigned pos = target == 3 ? received : received % ERASE_BYTES;
        unsigned n = min(size, ERASE_BYTES - received % ERASE_BYTES);
        if (target != 5)
            memcpy(BUFFER + pos, src, n);
        received += n;
        src += n;
        size -= n;
        if (!(received % ERASE_BYTES)) {
            if (target <= 2) {
                int rc = flush(BUFFER, ERASE_BYTES);
                if (rc)
                    return rc;
            } else {
                show(0);
            }
        }
    }
    return 0;
}

static bool valid_sbi(void)
{
    if (total < sizeof(struct fdt_header) || fdt_check_full(BUFFER, total) ||
        fdt_totalsize(BUFFER) != total)
        return false;
    int image = fdt_path_offset(BUFFER, "/images/opensbi");
    int config = fdt_path_offset(BUFFER, "/configurations/normal");
    int len, hashlen;
    const char *name = fdt_getprop(BUFFER, config, "firmware", &len);
    if (image < 0 || !name || len != 8 || memcmp(name, "opensbi", 8) ||
        fdt_first_subnode(BUFFER, fdt_path_offset(BUFFER, "/images")) != image ||
        fdt_next_subnode(BUFFER, image) != -FDT_ERR_NOTFOUND)
        return false;
    const u8 *fw = fdt_getprop(BUFFER, image, "data", &len);
    const fdt32_t *hash = fdt_getprop(BUFFER, fdt_subnode_offset(BUFFER, image, "hash"),
                                     "value", &hashlen);
    return fw && len > 0 && hash && hashlen == 4 && crc32(0, fw, len) == fdt32_ld(hash);
}

int flash_end(void)
{
    if (received != total)
        return -EINVAL;
    if (target == 3 && !valid_sbi())
        return -EBADMSG;
    if (target != 5) {
        while (durable < total) {
            unsigned n = min(total - durable, ERASE_BYTES);
            u8 *data = BUFFER + (target == 3 ? durable : 0);
            memset(data + n, 0xff, (-n) & 2047);
            int rc = flush(data, n);
            if (rc)
                return rc;
        }
        if (target == 2 && flush(NULL, 0))
            return -EIO;
    }
    show(1);
    return 0;
}

static int usb_start(void)
{
    unsigned flags = MAILBOX->flags;
    if (memcmp(MAILBOX->magic, "Mostima_", 8) || MAILBOX->mode != 1 ||
        memcmp(MAILBOX->ui, "UI", 2) || (flags & ~63u) || (flags & 24) == 24)
        return -EINVAL;
    if (flags & 16) {
        u8 hash[32];
        unsigned n = MAILBOX->bridge_size;
        if (n < 24 || n > 32768 || memcmp(BRIDGE + 12, "EPBRG001", 8))
            return -EINVAL;
        sha256(BRIDGE, n, hash);
        if (memcmp(hash, MAILBOX->bridge_hash, 32))
            return -EBADMSG;
    }
    if (flags & 3) {
        if (nand_unlock())
            return -EIO;
        bool scrub = flags & 2;
        unsigned end = nand_capacity();
        for (unsigned a = scrub ? 0 : NAND_DATA_BASE; a < end; a += ERASE_BYTES) {
            int good = nand_good(a);
            if (good < 0 || ((good || scrub) && nand_erase(a) && good))
                return -EIO;
        }
    }
    return dfu_run(flags);
}

int maintenance_run(bool usb)
{
    int rc = falcon_nand_init();
    flash_screen(usb);
    if (!rc)
        rc = usb ? usb_start() : ota_run();
    if (rc)
        flash_progress("FAILED", 0, 0, 0, 0, 0, -1);
    return rc;
}
