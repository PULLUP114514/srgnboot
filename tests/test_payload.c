/* SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <libfdt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <zlib.h>
#include "nand.h"
#include "payload.h"

static const char *identity;
static bool corrupt_sbi;
static bool corrupt_tree, missing_mixer;
static bool slow_spi, reserved_tail;
static int panel_stops;
static unsigned capacity = 128U << 20, limit = 100000000;
static bool hyf2;

unsigned nand_capacity(void) { return capacity; }
unsigned nand_linux_max_hz(void) { return limit; }
int nand_one_cycle_75mhz(void) { return hyf2; }

static void check_nand(const void *dt, unsigned mhz)
{
	int flash = fdt_path_offset(dt, "/soc/spi@4026000/flash@0");
	int parts = fdt_subnode_offset(dt, flash, "partitions");
	int data = fdt_subnode_offset(dt, parts, "partition@2740000");
	const fdt32_t *reg = fdt_getprop(dt, data, "reg", NULL);
	assert(reg && fdt32_ld(reg) == NAND_DATA_BASE);
	assert(fdt32_ld(reg + 1) == capacity - NAND_DATA_BASE);
	assert(fdt32_ld(fdt_getprop(dt, flash, "spi-max-frequency", NULL)) == mhz * 1000000U);
	assert(!!fdt_getprop(dt, flash, "allwinner,spi-one-cycle-at-75mhz", NULL) ==
	       (hyf2 && mhz == 75));
}

void epass_panel_stop(void)
{
	++panel_stops;
}

static void modify_fit(void *fit)
{
	int len;
	int node = fdt_path_offset(fit, "/images/fdt-srgncity");
	char *image = fdt_getprop_w(fit, node, "data", &len);
	assert(image && len > 0);
	if (corrupt_tree) {
		image[0] ^= 1;
		return;
	}
	void *dt = malloc(len);
	assert(dt);
	memcpy(dt, image, len);
	if (missing_mixer) {
		/* The screen can initialize but the firmware's direct IOVA
		 * mapping cannot be handed to Linux. */
		int mixer = fdt_path_offset(dt, "/soc/mixer@5100000");
		assert(mixer >= 0 && !fdt_set_name(dt, mixer, "other@5100000"));
	}
	int flash = fdt_path_offset(dt, "/soc/spi@4026000/flash@0");
	if (slow_spi)
		assert(!fdt_setprop_inplace_u32(dt, flash, "spi-max-frequency", 40000000));
	if (reserved_tail) {
		int parts = fdt_subnode_offset(dt, flash, "partitions");
		int first = fdt_first_subnode(dt, parts);
		fdt32_t reg[] = { cpu_to_fdt32(128U << 20), cpu_to_fdt32(0x40000) };
		assert(!fdt_setprop_inplace(dt, first, "reg", reg, sizeof(reg)));
	}
	memcpy(image, dt, len);
	free(dt);
	int hash = fdt_subnode_offset(fit, node, "hash");
	fdt32_t *sum = fdt_getprop_w(fit, hash, "value", NULL);
	assert(sum);
	fdt32_st(sum, crc32(0, (Bytef *)image, len));
}

static int injected_error, reported_error;
static unsigned fail_offset;

void falcon_fit_error(unsigned base, unsigned offset, int error)
{
	assert(base == 0x140000 && offset == fail_offset);
	reported_error = error;
}

int falcon_nand_read(unsigned base, unsigned span, unsigned offset, void *dst, unsigned size)
{
	if (injected_error && offset == fail_offset)
		return injected_error;
	assert(offset <= span && size <= span - offset);
	const bool sbi = base == 0x40000;
	assert(sbi || base == 0x140000);
	const bool kernel = !sbi && offset >= 0x100000;
	FILE *f = fopen(sbi ? "opensbi.itb" : kernel ? "kernel.itb" : "dtbs.itb", "rb");
	assert(f);
	assert(!fseek(f, kernel ? offset - 0x100000 : offset, SEEK_SET));
	assert(fread(dst, 1, size, f) == size);
	assert(!fclose(f));
	if (!sbi && !kernel && offset == 2048 && (corrupt_tree || missing_mixer || slow_spi || reserved_tail))
		modify_fit((char *)dst - offset);
	if (sbi && corrupt_sbi && offset == 2048)
		((unsigned char *)dst)[0] ^= 1;
	return 0;
}

static void image_matches(const char *path, unsigned long address)
{
	unsigned char buf[8192];
	FILE *f = fopen(path, "rb");
	assert(f);
	size_t count;
	while ((count = fread(buf, 1, sizeof(buf), f))) {
		assert(!memcmp(buf, (void *)address, count));
		address += count;
	}
	assert(!ferror(f));
	assert(!fclose(f));
}

static unsigned DefaultBrightness(const void *dt)
{
	int len, bl = fdt_path_offset(dt, "/backlight");
	const fdt32_t *level = fdt_getprop(dt, bl, "default-brightness-level", &len);
	assert(level && len == sizeof(*level));
	return fdt32_ld(level);
}

static void TestChargeBoot(void)
{
	static const char *const normal[] = {
		"", "charge=", "charge=0", "charge=01", "charge=10", "charge=1 ",
		"charge=1x", "recharge=1", "#charge=1", "model=charge=1",
		"extracmd=charge=1", "extracmd=quiet charge=1 -- arg", "charge=1\ncharge=0",
	};
	for (unsigned i = 0; i < sizeof(normal) / sizeof(*normal); ++i)
		assert(!falcon_read_identity(normal[i]) && !FalconSelectChargeBoot(true));

	assert(!falcon_read_identity("charge=1\n"));
	assert(!FalconSelectChargeBoot(false)); /* Direct FEL */
	assert(FalconSelectChargeBoot(true));
	assert(!FalconSelectChargeBoot(true));
	assert(!falcon_read_identity("charge=1"));
	assert(!falcon_read_identity("platform=srgncity\n") && !FalconSelectChargeBoot(true));

	const char *mode = "verbose=2\nextracmd=quiet foo=\"a -- b\" -- arg\ncharge=1\r\n";
	assert(!falcon_read_identity(mode) && FalconSelectChargeBoot(true));
	assert(!FalconSelectChargeBoot(true));
	struct falcon_boot_info info;
	assert(!falcon_load(true, &info) && info.display_active && !panel_stops);
	void *dt = (void *)FALCON_DTB_ADDR;
	int chosen = fdt_path_offset(dt, "/chosen");
	assert(fdt_getprop(dt, chosen, "srgn,keep-boot-display", NULL));
	assert(fdt_path_offset(dt, "/chosen/framebuffer@43a01000") >= 0);
	const char *args = fdt_getprop(dt, chosen, "bootargs", NULL);
	assert(args && strstr(args, " init=/preinit ") && strstr(args, " quiet foo=\"a -- b\" -- arg"));
	assert(!strstr(args, "charge=") && DefaultBrightness(dt) == 5);
	assert(!strcmp(fdt_getprop(dt, chosen, "srgn,bootinfo", NULL), mode));
	void *fast = falcon_fast_console_tree();
	assert(fast && DefaultBrightness(fast) == 5);
	const char *fast_args = fdt_getprop(fast, fdt_path_offset(fast, "/chosen"), "bootargs", NULL);
	assert(fast_args && strstr(fast_args, " init=/preinit ") && !strstr(fast_args, "charge="));
	assert(!falcon_load(false, &info) && !info.display_active);
	assert(DefaultBrightness(dt) == 5 && !panel_stops);
}

int main(int argc, char **argv)
{
	assert(argc == 2 && !chdir(argv[1]));
	assert(mmap((void *)FALCON_SBI_ADDR, 64 << 20, PROT_READ | PROT_WRITE,
		    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == (void *)FALCON_SBI_ADDR);
	for (fail_offset = 0; fail_offset <= 2048; fail_offset += 2048) {
		int errors[] = {-5, -74};
		for (unsigned i = 0; i < 2; ++i) {
			struct falcon_boot_info invalid;
			injected_error = errors[i];
			reported_error = 0;
			assert(falcon_load(false, &invalid) == (fail_offset ? -34 : -31));
			assert(reported_error == injected_error);
		}
	}
	injected_error = 0;
	puts("FIT header and payload read errors reported with original offset and code");
	TestChargeBoot();
	check_nand((void *)FALCON_DTB_ADDR, 100);
	capacity = 256U << 20;
	limit = 75000000;
	hyf2 = true;
	identity = "platform=srgncity\r\nmodel=ArkEPassNext R0.6\nextracmd=example=1";
	for (unsigned v = 0; v < 3; ++v) {
		char field[] = "verbose=0\r\n";
		field[8] += v;
		assert(!falcon_read_identity(field) && falcon_verbose == v);
	}
	assert(!falcon_read_identity("verbose=22") && falcon_verbose == 1);
	assert(!falcon_read_identity("") && falcon_verbose == 1);
	struct falcon_boot_info info;
	falcon_prefetch_kernel();
	assert(!falcon_read_identity(identity) && !falcon_load(true, &info));
	assert(info.display_active && info.dt_fit_bytes && info.sbi_fit_bytes && info.kernel_fit_bytes);
	assert(!strcmp(falcon_model(), "ArkEPassNext R0.6"));
	image_matches("fw_dynamic.bin", FALCON_SBI_ADDR);
	image_matches("Image", FALCON_KERNEL_ADDR);
	void *dt = (void *)FALCON_DTB_ADDR;
	check_nand(dt, 75);
	assert(DefaultBrightness(dt) == 5);
	assert(!strcmp(fdt_getprop(dt, 0, "model", NULL), "ArkEPassNext R0.6"));
	assert(!strcmp(fdt_getprop(dt, 0, "srgn,platform", NULL), "srgncity"));
	assert(fdt_node_offset_by_compatible(dt, -1, "rhodesisland,epassnext-panel") >= 0);
	int chosen = fdt_path_offset(dt, "/chosen");
	assert(fdt_getprop(dt, chosen, "srgn,keep-boot-display", NULL));
	const char *args = fdt_getprop(dt, chosen, "bootargs", NULL);
	assert(args && strstr(args, "root=ubi0:rootfs") && strstr(args, " example=1"));
	void *fast = falcon_fast_console_tree();
	assert(fast && fast != dt && !fdt_check_full(fast, fdt_totalsize(fast)));
	check_nand(fast, 75);
	int fast_chosen = fdt_path_offset(fast, "/chosen");
	const char *fast_args = fdt_getprop(fast, fast_chosen, "bootargs", NULL);
	assert(strstr(fast_args, "console=ttyS3,500000n8") && strstr(fast_args, " example=1"));
	assert(!strcmp(fdt_getprop(fast, fast_chosen, "stdout-path", NULL), "serial3:500000n8"));
	assert(fdt32_ld(fdt_getprop(fast, fdt_path_offset(fast, "serial3"),
				   "current-speed", NULL)) == 500000);
	assert(strstr(args, "console=ttyS3,115200n8"));
	assert(!strcmp(fdt_getprop(dt, chosen, "stdout-path", NULL), "serial3:115200n8"));
	int region = fdt_path_offset(dt, "/reserved-memory/splash-fb@43a00000");
	int fb = fdt_path_offset(dt, "/chosen/framebuffer@43a01000");
	int mixer = fdt_path_offset(dt, "/soc/mixer@5100000");
	assert(region >= 0 && fb >= 0 && mixer >= 0);
	assert(!fdt_node_check_compatible(dt, fb, "rhodesisland,epass-c8-framebuffer"));
	assert(fdt_node_check_compatible(dt, fb, "simple-framebuffer") == 1);
	int len;
	const fdt32_t *reg = fdt_getprop(dt, fb, "reg", &len);
	assert(reg && len == 16 && fdt32_ld(reg) == 0x43a01000 &&
	       fdt32_ld(reg + 1) == 720u * 1280 &&
	       fdt32_ld(reg + 2) == 0x43a00c00 && fdt32_ld(reg + 3) == 256 * 4);
	assert(fdt32_ld(fdt_getprop(dt, fb, "stride", NULL)) == 720);
	assert(!strcmp(fdt_getprop(dt, fb, "format", NULL), "c8"));
	assert(fdt32_ld(fdt_getprop(dt, mixer, "srgn,boot-framebuffer", NULL)) ==
	       fdt_get_phandle(dt, fb));
	assert(fdt32_ld(fdt_getprop(dt, fb, "memory-region", NULL)) ==
	       fdt_get_phandle(dt, region));
	const fdt64_t *premap = fdt_getprop(dt, mixer, "sunxi-iova-premap", &len);
	assert(premap && len == 16 && fdt64_ld(premap) == 0x43a00000 &&
	       fdt64_ld(premap + 1) == 0xe2000);
	assert(fdt_path_offset(dt, "/soc/timer@14000000") >= 0);

	identity = "extracmd=console=ttyS3,9600n8\n";
	capacity = 512U << 20;
	limit = 24000000;
	assert(!falcon_read_identity(identity) && !falcon_load(false, &info) && !falcon_fast_console_tree());
	check_nand(dt, 24);
	identity = "platform=srgncity\nmodel=ArkEPassNext R0.5\n";
	assert(!falcon_read_identity(identity) && !falcon_load(false, &info));
	assert(!strcmp(fdt_getprop(dt, 0, "model", NULL), "ArkEPassNext R0.5"));
	chosen = fdt_path_offset(dt, "/chosen");
	assert(!fdt_getprop(dt, chosen, "srgn,keep-boot-display", NULL));
	assert(!strstr(fdt_getprop(dt, chosen, "bootargs", NULL), "example=1"));
	identity = "";
	assert(!falcon_read_identity(identity) && !falcon_load(false, &info));
	assert(!strcmp(fdt_getprop(dt, 0, "model", NULL), "ArkEPassNext"));
	chosen = fdt_path_offset(dt, "/chosen");
	assert(!fdt_getprop(dt, chosen, "srgn,keep-boot-display", NULL));
	assert(fdt_path_offset(dt, "/reserved-memory/splash-fb@43a00000") < 0 && !panel_stops);
	corrupt_tree = true;
	assert(!falcon_read_identity(identity) && falcon_load(true, &info) == -41);
	corrupt_tree = false;
	slow_spi = true;
	limit = 75000000;
	assert(!falcon_read_identity(identity) && !falcon_load(false, &info));
	check_nand(dt, 40);
	slow_spi = false;
	hyf2 = false;
	assert(!falcon_read_identity(identity) && !falcon_load(false, &info));
	check_nand(dt, 75);
	limit = 80000000;
	assert(!falcon_read_identity(identity) && !falcon_load(false, &info));
	check_nand(dt, 80);
	reserved_tail = true;
	assert(!falcon_read_identity(identity) && falcon_load(false, &info) == -45);
	reserved_tail = false;
	identity = "platform=srgncity\nmodel=ArkEPassNext R0.6\n";
	missing_mixer = true;
	assert(!falcon_read_identity(identity) && !falcon_load(true, &info));
	assert(panel_stops == 1 && !info.display_active);
	assert(DefaultBrightness(dt) == 5);
	assert(!strcmp(fdt_getprop(dt, 0, "model", NULL), "ArkEPassNext R0.6"));
	assert(fdt_path_offset(dt, "/reserved-memory/splash-fb@43a00000") < 0);
	assert(fdt_path_offset(dt, "/soc/other@5100000") >= 0);
	missing_mixer = false;
	identity = "platform=bad\n";
	assert(falcon_read_identity(identity) < 0);
	identity = "future_key=value\n";
	assert(!falcon_read_identity(identity) && !falcon_load(true, &info));
	assert(!strcmp(fdt_getprop(dt, fdt_path_offset(dt, "/chosen"), "srgn,bootinfo", NULL), identity));
	char malformed[SRGN_BOOTINFO_SIZE];
	memset(malformed, 1, sizeof(malformed));
	assert(falcon_read_identity(malformed) < 0);
	identity = "";
	corrupt_sbi = true;
	assert(!falcon_read_identity(identity) && falcon_load(true, &info) == -17);
	puts("Falcon payload, identity, handoff, headless boot and CRC checks passed");
}
