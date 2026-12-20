/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <libfdt.h>
#include <zlib.h>
#include "nand.h"
#include "payload.h"
#include "recovery/platform.h"

#define SBI_BASE 0x00040000u
#define SBI_SPAN 0x00100000u
#define PREFETCH_ADDR ((void *)0x42500000UL)
#define PREFETCH_BYTES (768u * 1024)
#define BOOT_BASE 0x00140000u
#define BOOT_SPAN 0x00a00000u
#define KERNEL_OFFSET 0x00100000u
#define FIT_ADDR 0x41000000UL
#define DTB_CAPACITY 0x00100000u
#define OVERLAY_ADDR 0x42200000UL
#define PLATFORM "srgncity"
#define KERNEL_LIMIT (FIT_ADDR - FALCON_KERNEL_ADDR)

extern const unsigned char falcon_handoff[], falcon_handoff_end[];

struct board_identity {
    const char *model;
    const char *extra_cmdline, *bootinfo;
    bool charge;
};
static struct board_identity board;
unsigned falcon_verbose = 1;
static unsigned prefetched;

const char *falcon_model(void)
{
    return board.model;
}

int falcon_read_identity(const char *bootinfo)
{
    /* The split strings must survive FIT decompression until the DT is built. */
    char *fields = (char *)(INFLATE_ARENA + INFLATE_ARENA_SIZE);
    unsigned used = 0;
    while (used < SRGN_BOOTINFO_SIZE && bootinfo[used])
        ++used;
    if (used == SRGN_BOOTINFO_SIZE)
        return -40;
    board = (struct board_identity){ .model = "ArkEPassNext",
                                     .bootinfo = bootinfo };
    falcon_verbose = 1;
    memcpy(fields, bootinfo, used + 1);
    for (char *line = fields; *line;) {
        char *end = strchr(line, '\n');
        if (end)
            *end++ = 0;
        else
            end = line + strlen(line);
        char *key = line;
        line = end;
        char *value = strchr(key, '=');
        if (!value || *key == '#')
            continue;
        *value++ = 0;
        unsigned len = strlen(value);
        if (len && value[len - 1] == '\r')
            value[--len] = 0;
        if (!strcmp(key, "charge"))
            board.charge = len == 1 && *value == '1';
        else if (!len)
            continue;
        else if (!strcmp(key, "platform")) {
            if (strcmp(value, PLATFORM))
                return -40;
        } else if (!strcmp(key, "model")) {
            if (len <= 48)
                board.model = value;
        } else if (!strcmp(key, "extracmd"))
            board.extra_cmdline = value;
        else if (!strcmp(key, "verbose") && len == 1 && *value >= '0' && *value <= '2')
            falcon_verbose = *value - '0';
    }
    return 0;
}

bool FalconSelectChargeBoot(bool bmc_boot)
{
    /* Consume the BMC-only field once. Never parse or rewrite Linux arguments. */
    if (!bmc_boot || !board.charge)
        return false;
    board.charge = false;
    return true;
}

__attribute__((weak)) void falcon_payload_mark(const char *name)
{
	(void)name;
}

/* Separate from FIT_ADDR: the DT and OpenSBI FITs still use that buffer first. */
void falcon_prefetch_kernel(void)
{
	const unsigned first = 2048;
	prefetched = 0;
	if (falcon_nand_read(BOOT_BASE, BOOT_SPAN, KERNEL_OFFSET, PREFETCH_ADDR, first) ||
	    fdt_check_header(PREFETCH_ADDR))
		return;
	unsigned size = fdt_totalsize(PREFETCH_ADDR);
	if (size < first || size > BOOT_SPAN - KERNEL_OFFSET)
		return;
	unsigned count = min(size, PREFETCH_BYTES);
	if (count > first && falcon_nand_read(BOOT_BASE, BOOT_SPAN, KERNEL_OFFSET + first,
	                                     (char *)PREFETCH_ADDR + first, count - first))
		return;
	prefetched = count;
}

static int read_fit_part(unsigned base, unsigned span, unsigned offset, void *dst, unsigned size)
{
	int rc = falcon_nand_read(base, span, offset, dst, size);
	if (rc)
		falcon_fit_error(base, offset, rc);
	return rc;
}

static int read_fit(unsigned base, unsigned span, unsigned offset, unsigned limit)
{
	void *fit = (void *)FIT_ADDR;
	unsigned first = 2048;
	if (base == BOOT_BASE && offset == KERNEL_OFFSET && prefetched) {
		first = prefetched;
		prefetched = 0;
		memcpy(fit, PREFETCH_ADDR, first);
	} else if (read_fit_part(base, span, offset, fit, first))
		return -1;
	if (fdt_check_header(fit))
		return -2;
	unsigned size = fdt_totalsize(fit);
	if (size > limit || size > span - offset)
		return -3;
	if (size > first && read_fit_part(base, span, offset + first,
					     (char *)fit + first, size - first))
		return -4;
	return fdt_check_full(fit, size) ? -5 : 0;
}

static bool string_is(int node, const char *prop, const char *value)
{
	int size;
	const char *data = fdt_getprop((void *)FIT_ADDR, node, prop, &size);
	return data && (unsigned)size == strlen(value) + 1 && !memcmp(data, value, size);
}

static bool address_is(int node, const char *prop, uint32_t expected)
{
	int size;
	const fdt32_t *data = fdt_getprop((void *)FIT_ADDR, node, prop, &size);
	if (!data)
		return false;
	if (size == 8 && fdt32_ld(data++) == 0)
		size = 4;
	return size == 4 && fdt32_ld(data) == expected;
}

static const unsigned char *checked_image(int node, int *size)
{
	void *fit = (void *)FIT_ADDR;
	int hash = fdt_subnode_offset(fit, node, "hash");
	if (hash < 0 || !string_is(hash, "algo", "crc32"))
		return NULL;
	int hlen;
	const fdt32_t *expected = fdt_getprop(fit, hash, "value", &hlen);
	const unsigned char *data = fdt_getprop(fit, node, "data", size);
	if (!data || *size <= 0 || !expected || hlen != sizeof(*expected) ||
	    crc32(0, data, *size) != fdt32_ld(expected))
		return NULL;
	return data;
}

static int load_sbi(void)
{
	void *fit = (void *)FIT_ADDR;
	int rc = read_fit(SBI_BASE, SBI_SPAN, 0, SBI_SPAN);
	if (rc)
		return -10 + rc;
	int node = fdt_path_offset(fit, "/images/opensbi");
	if (node < 0 || !string_is(node, "type", "firmware") ||
	    !string_is(node, "os", "opensbi") || !string_is(node, "arch", "riscv") ||
	    !string_is(node, "compression", "none") ||
	    !address_is(node, "load", FALCON_SBI_ADDR) ||
	    !address_is(node, "entry", FALCON_SBI_ADDR))
		return -16;
	int size;
	const unsigned char *image = checked_image(node, &size);
	if (!image)
		return -17;
	memcpy((void *)FALCON_SBI_ADDR, image, size);
	falcon_payload_mark("sbi-loaded");
	return 0;
}

static int load_kernel(void)
{
	void *fit = (void *)FIT_ADDR;
	unsigned char *kernel = (void *)FALCON_KERNEL_ADDR;
	int rc = read_fit(BOOT_BASE, BOOT_SPAN, KERNEL_OFFSET, BOOT_SPAN - KERNEL_OFFSET);
	if (rc)
		return -20 + rc;
	falcon_payload_mark("kernel-fit-read");
	int node = fdt_path_offset(fit, "/images/kernel");
	if (node < 0 || !string_is(node, "type", "kernel") ||
	    !string_is(node, "os", "linux") || !string_is(node, "arch", "riscv") ||
	    !string_is(node, "compression", "gzip") ||
	    !address_is(node, "load", FALCON_KERNEL_ADDR) ||
	    !address_is(node, "entry", FALCON_KERNEL_ADDR))
		return -26;
	int len;
	const unsigned char *gzip = checked_image(node, &len);
	if (!gzip)
		return -28;
	falcon_payload_mark("kernel-verified");
	int size = falcon_gunzip(gzip, len, kernel, KERNEL_LIMIT);
	if (size < 64 || memcmp(kernel + 56, "RSC\x05", 4))
		return -29;
	uint64_t effective_size;
	memcpy(&effective_size, kernel + 16, sizeof(effective_size));
	if (effective_size < (unsigned)size || effective_size > KERNEL_LIMIT)
		return -30;
	falcon_payload_mark("kernel-inflated");
	return 0;
}

static int prepare_board_tree(bool boot_display)
{
	void *fit = (void *)FIT_ADDR;
	int node = fdt_path_offset(fit, "/images/fdt-" PLATFORM);
	if (node < 0 || !string_is(node, "type", "flat_dt") ||
	    !string_is(node, "compression", "none"))
		return -41;
	int len;
	const void *data = checked_image(node, &len);
	if (!data || (unsigned)len > DTB_CAPACITY)
		return -41;

	/* FIT inline properties may only be four-byte aligned. */
	void *aligned = (void *)OVERLAY_ADDR;
	void *dtb = (void *)FALCON_DTB_ADDR;
	memcpy(aligned, data, len);
	if (fdt_check_full(aligned, len) || fdt_open_into(aligned, dtb, DTB_CAPACITY))
		return -41;
	const char *platform = fdt_getprop(dtb, 0, "srgn,platform", &len);
	if (!platform || len != sizeof(PLATFORM) || memcmp(platform, PLATFORM, sizeof(PLATFORM)))
		return -41;
	if (boot_display) {
		memcpy(aligned, falcon_handoff, falcon_handoff_end - falcon_handoff);
		if (fdt_overlay_apply(dtb, aligned))
			return -44;
	}
	return 0;
}

static int fixup_nand(void *dtb)
{
	int flash = fdt_path_offset(dtb, "/soc/spi@4026000/flash@0");
	int len;
	unsigned limit = nand_linux_max_hz();
	fdt32_t *hz = fdt_getprop_w(dtb, flash, "spi-max-frequency", &len);
	if (!hz || len != 4 || !fdt32_ld(hz) || !limit)
		return -45;
	fdt32_st(hz, min(fdt32_ld(hz), limit));

	/* DT node order need not match physical address order. */
	int parts = fdt_subnode_offset(dtb, flash, "partitions");
	int data = fdt_subnode_offset(dtb, parts, "partition@2740000");
	const char *label = fdt_getprop(dtb, data, "label", &len);
	if (!label || len != 5 || memcmp(label, "data", 5))
		return -45;
	int part;
	fdt_for_each_subnode(part, dtb, parts) {
		if (part == data)
			continue;
		const fdt32_t *r = fdt_getprop(dtb, part, "reg", &len);
		if (!r || len != 8 || fdt32_ld(r) >= NAND_DATA_BASE ||
		    fdt32_ld(r + 1) > NAND_DATA_BASE - fdt32_ld(r))
			return -45;
	}
	fdt32_t *reg = fdt_getprop_w(dtb, data, "reg", &len);
	if (!reg || len != 8 || fdt32_ld(reg) != NAND_DATA_BASE ||
	    fdt32_ld(reg + 1) != (128U << 20) - NAND_DATA_BASE)
		return -45;
	fdt32_st(reg + 1, nand_capacity() - NAND_DATA_BASE);
	if (nand_one_cycle_75mhz() && fdt32_ld(hz) == 75000000U &&
	    fdt_setprop(dtb, flash, "allwinner,spi-one-cycle-at-75mhz", NULL, 0))
		return -45;
	return 0;
}

static int load_dtb(bool *boot_display)
{
	int rc = read_fit(BOOT_BASE, BOOT_SPAN, 0, KERNEL_OFFSET);
	if (rc)
		return -30 + rc;
	rc = prepare_board_tree(*boot_display);
	if (rc == -44) {
		epass_panel_stop();
		*boot_display = false;
		falcon_payload_mark("linux-panel-init");
		/* A failed libfdt overlay can invalidate both blobs. */
		rc = prepare_board_tree(false);
	}
	if (rc)
		return rc;
	void *dtb = (void *)FALCON_DTB_ADDR;
	if (fixup_nand(dtb) || fdt_setprop_string(dtb, 0, "model", board.model))
		return -45;
	int chosen = fdt_path_offset(dtb, "/chosen");
	if (*board.bootinfo && fdt_setprop_string(dtb, chosen, "srgn,bootinfo", board.bootinfo))
		return -45;
	int len;
	const char *args = fdt_getprop(dtb, chosen, "bootargs", &len);
	if (!args || len < 2 || args[len - 1])
		return -45;
	if (board.extra_cmdline) {
		char *buf = (char *)OVERLAY_ADDR;
		size_t extra = strlen(board.extra_cmdline);
		if ((size_t)len + extra + 1 > DTB_CAPACITY)
			return -45;
		memcpy(buf, args, len - 1);
		buf[len - 1] = ' ';
		memcpy(buf + len, board.extra_cmdline, extra + 1);
		if (fdt_setprop(dtb, chosen, "bootargs", buf, len + extra + 1))
			return -45;
	}
	if (fdt_pack(dtb))
		return -46;
	/* OpenSBI appends the firmware/PMP reserved-memory nodes. */
	unsigned final_size = fdt_totalsize(dtb);
	if (final_size > DTB_CAPACITY - 65536)
		return -46;
	memset((char *)dtb + final_size, 0, 65536);
	fdt_set_totalsize(dtb, final_size + 65536);
	return 0;
}

int falcon_load(bool boot_display, struct falcon_boot_info *info)
{
	const void *fit = (const void *)FIT_ADDR;
	int rc = load_dtb(&boot_display);
	if (rc)
		return rc;
	info->display_active = boot_display;
	info->dt_fit_bytes = fdt_totalsize(fit);
	rc = load_sbi();
	if (rc)
		return rc;
	info->sbi_fit_bytes = fdt_totalsize(fit);
	rc = load_kernel();
	if (!rc)
		info->kernel_fit_bytes = fdt_totalsize(fit);
	return rc;
}

void *falcon_fast_console_tree(void)
{
    void *dt = (void *)OVERLAY_ADDR;
    const void *base = (const void *)FALCON_DTB_ADDR;
    unsigned size = fdt_totalsize(base);
    if (size > DTB_CAPACITY || fdt_open_into(base, dt, size))
        return NULL;
    int chosen = fdt_path_offset(dt, "/chosen"), len;
    const char *path = fdt_getprop(dt, chosen, "stdout-path", &len);
    static const char normal[] = "serial3:115200n8", fast[] = "serial3:500000n8";
    if (!path || len != sizeof(normal) || memcmp(path, normal, sizeof(normal)))
        return NULL;
    int uart = fdt_path_offset(dt, "serial3");
    if (uart < 0 || uart != fdt_path_offset(dt, "/soc/serial@2500c00"))
        return NULL;
    char *args = fdt_getprop_w(dt, chosen, "bootargs", &len);
    if (!args || len < 2 || args[len - 1])
        return NULL;
    char *rate = NULL;
    static const char console[] = "console=ttyS3,115200n8";
    for (char *p = args; *p;) {
        while (*p == ' ' || *p == '\t')
            ++p;
        char *begin = p;
        while (*p && *p != ' ' && *p != '\t')
            ++p;
        if (p - begin >= 8 && !memcmp(begin, "console=", 8)) {
            /* Explicit bootinfo console overrides belong to the maintainer. */
            if (rate || p - begin != sizeof(console) - 1 ||
                memcmp(begin, console, sizeof(console) - 1))
                return NULL;
            rate = begin + sizeof("console=ttyS3,") - 1;
        }
    }
    if (!rate)
        return NULL;
    memcpy(rate, "500000", 6);
    if (fdt_setprop_inplace(dt, chosen, "stdout-path", fast, sizeof(fast)) ||
        fdt_setprop_u32(dt, uart, "current-speed", 500000))
        return NULL;
    return dt;
}
