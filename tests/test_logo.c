/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <zlib.h>
#include "boot_logo.h"
#include "payload.h"
#define BOOT_LOG_MOVE memmove
#define BOOT_LOG_FILL memset
#include "boot-console.h"

static unsigned read_file(const char *path, void *out, unsigned capacity)
{
    FILE *file = fopen(path, "rb");
    assert(file);
    unsigned bytes = fread(out, 1, capacity, file);
    assert(!ferror(file) && fgetc(file) == EOF);
    fclose(file);
    return bytes;
}

static uint32_t get(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static void put(uint8_t *p, uint32_t v)
{
    memcpy(p, &v, sizeof(v));
}

static void checksum(const uint8_t *egon, unsigned length)
{
    uint32_t sum = 0;
    for (unsigned i = 0; i < length; i += sizeof(sum))
        sum += i == 12 ? 0x5f0a6c39 : get(egon + i);
    assert(get(egon + 12) == sum);
}

static unsigned gzip_raw(const uint8_t *raw, unsigned length, uint8_t *out)
{
    z_stream s = {0};
    assert(deflateInit2(&s, 9, Z_DEFLATED, 31, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    s.next_in = (Bytef *)raw;
    s.avail_in = length;
    s.next_out = out;
    s.avail_out = LOGO_GZIP_MAX;
    assert(deflate(&s, Z_FINISH) == Z_STREAM_END);
    unsigned count = s.total_out;
    assert(deflateEnd(&s) == Z_OK);
    return count;
}

static const uint32_t sid[] = {0x01234567, 0x89abcdef, 0, 0xffffffff};

static void check_footer(uint32_t *palette, struct boot_screen_colors colors)
{
    uint8_t *pixels = (void *)(palette + LOGO_COLORS);
    uint8_t *bar = pixels + (BOOT_FOOTER_Y + 49) * PANEL_WIDTH + 24;
    assert(bar[0] == colors.index[TITLE] && bar[BOOT_SEGMENT_WIDTH / 2] == colors.index[BACKGROUND]);
    for (unsigned stage = SBI_PENDING; stage <= USERSPACE_PENDING; ++stage) {
        unsigned left = (stage - SBI_PENDING + 1) * BOOT_SEGMENT_PITCH;
        assert(bar[left] == colors.index[stage] && palette[bar[left]] == 0xff000000);
        assert(bar[left] != colors.index[BACKGROUND]);
        unsigned strokes = 0;
        for (unsigned i = BOOT_FOOTER_OFFSET; i < PANEL_WIDTH * PANEL_HEIGHT; ++i)
            if (pixels[i] == colors.index[stage]) {
                pixels[i] = colors.index[TITLE];
                ++strokes;
            }
        assert(strokes > BOOT_SEGMENT_WIDTH * 6 && bar[left] == colors.index[TITLE]);
    }
}

static void check_bios(uint32_t *palette)
{
    struct boot_screen_colors colors =
        boot_screen_draw(palette, LOGO_EMPTY, "ArkEPassNext R0.6", 64, "MX35LF1GE4AB 128 MiB", sid);
    const uint8_t (*pixels)[PANEL_WIDTH] = (const void *)(palette + LOGO_COLORS);
    assert(palette[0] == 0xff000000 && palette[1] == 0xffeeeeee && palette[2] == 0xffffe66b);
    assert(pixels[47][24] == 0 && pixels[54][24] == 2);
    assert(pixels[28][156] == 2 && pixels[24][588] == 1);
    assert(pixels[100][32] == 1 && pixels[126][24] == 1 && pixels[148][156] == 1);
    assert(!pixels[166][24] && !pixels[188][24] && !pixels[210][32] && !pixels[512][232]);
    boot_screen_touch(palette, colors, "006206200123456789abcdef10325476");
    assert(pixels[166][24] == colors.index[TEXT]);
    assert(memchr(&pixels[166][24 + 22 * 12], colors.index[TEXT],
                  14 * PANEL_WIDTH - (24 + 22 * 12)));
    check_footer(palette, colors);
    const struct falcon_boot_info info = { .dt_fit_bytes = 4096, .sbi_fit_bytes = 262144,
                                           .kernel_fit_bytes = 3145728 };
    boot_screen_handoff(palette, colors, &info, FALCON_SBI_ADDR);
    assert(pixels[188][24] && pixels[210][32]);
    assert(pixels[BOOT_FOOTER_Y + 49][24 + BOOT_SEGMENT_WIDTH - 1] == colors.index[TITLE]);
    boot_screen_status(palette, colors, "NO TouchPad!", "Please press key or touch to continue........");
    assert(pixels[246][24] == 1 && pixels[268][24] == 1 && pixels[278][554] == 1);
    assert(pixels[188][24] && pixels[210][32] && !pixels[290][24]);
}

static void check_custom(uint32_t *palette, bool full_palette)
{
    uint8_t (*pixels)[PANEL_WIDTH] = (void *)(palette + LOGO_COLORS);
    if (full_palette) {
        for (unsigned y = 0; y < LOGO_HEIGHT; ++y)
            for (unsigned x = 0; x < LOGO_WIDTH; ++x)
                ((uint8_t *)(palette + LOGO_COLORS))[y * LOGO_WIDTH + x] = x % LOGO_COLORS;
    }
    struct boot_screen_colors colors =
        boot_screen_draw(palette, LOGO_CUSTOM, "ArkEPassNext R0.6", 64, "MX35LF1GE4AB 128 MiB", sid);
    assert(palette[pixels[47][24]] == 0xff000000);
    assert(palette[pixels[54][24]] == 0xffffe66b);
    assert(palette[pixels[24][588]] == 0xffeeeeee);

    unsigned changed = 0;
    for (unsigned y = 212; y < BOOT_FOOTER_Y; ++y) {
        for (unsigned x = 0; x < PANEL_WIDTH; ++x) {
            if (x < LOGO_X || x >= LOGO_X + LOGO_WIDTH || y < LOGO_Y || y >= LOGO_Y + LOGO_HEIGHT) {
                assert(palette[pixels[y][x]] == 0xff000000);
                continue;
            }
            unsigned gray = full_palette ? (x - LOGO_X) % LOGO_COLORS : 37;
            uint32_t before = 0xff000000 | gray * 0x010101;
            uint32_t after = palette[pixels[y][x]];
            if (after != before) {
                ++changed;
                assert(full_palette && abs((int)(after & 255) - (int)gray) < BOOT_INKS);
            }
        }
    }
    if (full_palette)
        assert(changed && changed <= BOOT_INKS * (BOOT_FOOTER_Y - 212) * 3);

    check_footer(palette, colors);
    uint32_t center = palette[pixels[640][360]];
    boot_screen_status(palette, colors, "NO TouchPad!", "Please press key or touch to continue........");
    assert(palette[pixels[246][24]] == 0xffeeeeee && palette[pixels[278][554]] == 0xffeeeeee);
    assert(palette[pixels[640][360]] == center);
}

static void check_verbosity(const char *bootinfo)
{
    uint32_t *palette = (void *)LOGO_PALETTE_ADDR;
    uint8_t *pixels = (void *)BOOT_LOG_PIXELS;
    struct boot_console *con = (void *)BOOT_LOG_ADDR;
    assert(mmap(con, 0xe2000, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE |
                MAP_FIXED_NOREPLACE, -1, 0) == con);
    assert(mmap((void *)0x42a10000UL, 4096, PROT_READ | PROT_WRITE, MAP_ANONYMOUS |
                MAP_PRIVATE | MAP_FIXED_NOREPLACE, -1, 0) == (void *)0x42a10000UL);
    assert(!falcon_read_identity("verbose=0") && !falcon_verbose);
    struct boot_screen_colors colors = boot_screen_draw(palette, LOGO_EMPTY, "ArkEPassNext R0.6", 64, "", sid);
    assert(!memchr(pixels, colors.index[TITLE], LOGO_Y * PANEL_WIDTH));
    assert(memchr(pixels + LOGO_Y * PANEL_WIDTH, colors.index[TITLE], LOGO_HEIGHT * PANEL_WIDTH));
    assert(!memchr(pixels + BOOT_FOOTER_OFFSET, colors.index[TITLE], BOOT_FOOTER_BYTES));

    assert(!falcon_read_identity(bootinfo) && falcon_verbose == 1);
    colors = boot_screen_draw(palette, LOGO_EMPTY, "ArkEPassNext R0.6", 64, "", sid);
    boot_screen_bootinfo(palette, colors, bootinfo);
    assert(memchr(pixels + BOOT_LOG_TOP * PANEL_WIDTH, colors.index[TEXT],
                  (LOGO_Y - BOOT_LOG_TOP) * PANEL_WIDTH));

    unsigned long top = crc32(0, pixels, BOOT_LOG_TOP * PANEL_WIDTH);
    unsigned long footer = crc32(0, pixels + BOOT_FOOTER_OFFSET, BOOT_FOOTER_BYTES);
    boot_log_init(colors);
    assert(con->row == 5);
    unsigned x = 24, y = 188;
    for (const unsigned char *p = (const unsigned char *)bootinfo; *p; ++p) {
        if (*p == '\r') continue;
        if (*p == '\n' || x + 12 > PANEL_WIDTH - 24) {
            x = 24;
            y += 22;
            if (*p == '\n') continue;
        }
        assert(y + 14 < BOOT_FOOTER_Y);
        for (unsigned dy = 0; dy < 14; ++dy)
            for (unsigned dx = 0; dx < 10; ++dx) {
                bool ink = *p >= '!' && *p <= '~' && (con->glyph[*p - '!'][dx / 2] & (1u << (dy / 2)));
                assert(pixels[(y + dy) * PANEL_WIDTH + x + dx] == (ink ? con->fg : con->bg));
            }
        x += 12;
    }
    assert(!falcon_read_identity("verbose=2") && falcon_verbose == 2);
    unsigned long chip = crc32(0, pixels + BOOT_LOG_TOP * PANEL_WIDTH, BOOT_LOG_LINE);
    unsigned long ddr = crc32(0, pixels + (BOOT_LOG_TOP + BOOT_LOG_HEIGHT) * PANEL_WIDTH, BOOT_LOG_LINE);
    assert(chip != ddr);
    for (const char *p = bootinfo; *p; ++p)
        boot_log_put(*p);
    boot_screen_touch(palette, colors, NULL);
    const struct falcon_boot_info info = {.dt_fit_bytes = 1024};
    boot_screen_handoff(palette, colors, &info, FALCON_SBI_ADDR);
    footer = crc32(0, pixels + BOOT_FOOTER_OFFSET, BOOT_FOOTER_BYTES);
    while (con->row < BOOT_LOG_ROWS)
        boot_log_put('\n');
    assert(crc32(0, pixels + BOOT_LOG_TOP * PANEL_WIDTH, BOOT_LOG_LINE) == chip);
    boot_log_put('A');
    assert(crc32(0, pixels + BOOT_LOG_TOP * PANEL_WIDTH, BOOT_LOG_LINE) == ddr);
    assert(boot_console_valid(con) && con->row > 0);
    for (unsigned c = '!'; c <= '~'; ++c)
        assert(memcmp(con->glyph[c - '!'], (uint8_t[5]){0}, 5));
    for (unsigned i = 0; i < BOOT_LOG_ROWS + 5; ++i) {
        boot_log_put('A');
        boot_log_put('\r');
        boot_log_put('\n');
    }
    assert(con->row == BOOT_LOG_ROWS && !con->col);
    boot_console_put(con, pixels, 'Z');
    assert(con->row == BOOT_LOG_ROWS - 1 && con->col == 1);
    assert(pixels[BOOT_FOOTER_OFFSET - BOOT_LOG_LINE + 24] == colors.index[TEXT]);
    assert(crc32(0, pixels, BOOT_LOG_TOP * PANEL_WIDTH) == top);
    assert(crc32(0, pixels + BOOT_FOOTER_OFFSET, BOOT_FOOTER_BYTES) == footer);
}

static void check_maintenance(void)
{
    uint32_t *palette = (void *)LOGO_PALETTE_ADDR;
    uint8_t *fb = (void *)LOGO_FB_ADDR;
    const char *model = "ArkEPassNext";
    const char *nand = "W25N01GV 128 MiB";
    assert(!falcon_read_identity("verbose=1"));
    boot_screen_draw(palette, LOGO_EMPTY, model, 64, nand, sid);
    unsigned long header = crc32(0, fb, 166 * PANEL_WIDTH);
    assert(!falcon_read_identity("verbose=0"));
    for (unsigned usb = 0; usb < 2; ++usb) {
        flash_screen_draw(palette, usb, model, nand, sid, "platform=srgncity\nsource=FEL");
        assert(crc32(0, fb, 166 * PANEL_WIDTH) == header);
        assert(palette[TITLE] == 0xffffe66b && palette[TEXT] == 0xffeeeeee);
        unsigned long info = crc32(0, fb, 240 * PANEL_WIDTH);
        flash_screen_update(fb, "rootfs", 0xb40000, 0xd3ffff, 2097152, 2097152, 4194304, 0);
        uint8_t *bar = fb + BOOT_FOOTER_OFFSET + 48 * PANEL_WIDTH + 24;
        assert(bar[BOOT_SEGMENT_PITCH] == TITLE && bar[2 * BOOT_SEGMENT_PITCH] == BACKGROUND);
        unsigned end = 3 * BOOT_SEGMENT_PITCH + BOOT_SEGMENT_WIDTH - 1;
        flash_screen_update(fb, "rootfs", 0xb40000, 0xf3ffff, 4194304, 4194304, 4194304, 0);
        assert(bar[end] == BACKGROUND);
        flash_screen_update(fb, "rootfs", 0xb40000, 0xf3ffff, 4194304, 4194304, 4194304, 1);
        assert(bar[end] == TITLE && crc32(0, fb, 240 * PANEL_WIDTH) == info);
    }
}

int main(int argc, char **argv)
{
    assert(argc == 2 || argc == 3);
    const unsigned limit = 0x1e000;
    uint8_t *egon = calloc(1, limit);
    uint32_t *dest = malloc(LOGO_COLORS * 4 + PANEL_WIDTH * PANEL_HEIGHT);
    uint32_t *raw = calloc(1, LOGO_BYTES);
    assert(egon && dest && raw);
    assert(mmap((void *)0x42a00000UL, 65536, PROT_READ | PROT_WRITE,
                MAP_ANONYMOUS | MAP_PRIVATE | MAP_FIXED_NOREPLACE, -1, 0) == (void *)0x42a00000UL);
    unsigned base = read_file(argv[1], egon, limit);
    assert(!memcmp(egon + 4, "eGON.BT0", 8) && !memcmp(egon + 0x30, "SC8L", 4));
    assert(get(egon + 0x10) == base && get(egon + 0x34) == base && !(base & 1023));
    assert(get(egon + 0x38) == limit && base + LOGO_GZIP_MAX <= limit);
    checksum(egon, base);
    memset(dest, 0x82, LOGO_BYTES);
    assert(boot_logo_unpack(egon, base, limit, dest) == LOGO_EMPTY);
    check_bios(dest);
    uint8_t *member = egon + base;
    for (unsigned i = 0; i < LOGO_COLORS; ++i)
        raw[i] = 0xff000000 | i * 0x010101;
    memset(raw + LOGO_COLORS, 37, LOGO_BYTES - LOGO_COLORS * 4);
    unsigned n = gzip_raw((const uint8_t *)raw, LOGO_BYTES, member);
    /* Fill to exactly 64 KiB with a valid gzip FEXTRA field. */
    assert(member[3] == 0 && n + 2 < LOGO_GZIP_MAX);
    unsigned extra = LOGO_GZIP_MAX - n - 2;
    memmove(member + 12 + extra, member + 10, n - 10);
    member[3] = 4;
    member[10] = extra & 255;
    member[11] = extra >> 8;
    memset(member + 12, 0, extra);
    put(egon + 0x10, base + LOGO_GZIP_MAX);
    put(egon + 0x3c, LOGO_GZIP_MAX);
    assert(boot_logo_unpack(egon, base, limit, dest) == LOGO_CUSTOM);
    assert(!memcmp(dest, raw, LOGO_BYTES));
    check_custom(dest, false);
    assert(boot_logo_unpack(egon, base, limit, dest) == LOGO_CUSTOM);
    check_custom(dest, true);
    for (unsigned offset = 0x30; offset <= 0x3c; offset += 4) {
        egon[offset] ^= 1;
        assert(boot_logo_unpack(egon, base, limit, dest) == LOGO_BAD);
        egon[offset] ^= 1;
    }
    member[LOGO_GZIP_MAX - 8] ^= 1;
    assert(boot_logo_unpack(egon, base, limit, dest) == LOGO_BAD);
    n = gzip_raw((const uint8_t *)raw, LOGO_BYTES - 1, member);
    put(egon + 0x10, (base + n + 1023) & ~1023u);
    put(egon + 0x3c, n);
    assert(boot_logo_unpack(egon, base, limit, dest) == LOGO_BAD);
    raw[7] = 0x00332211;
    n = gzip_raw((const uint8_t *)raw, LOGO_BYTES, member);
    put(egon + 0x10, (base + n + 1023) & ~1023u);
    put(egon + 0x3c, n);
    assert(boot_logo_unpack(egon, base, limit, dest) == LOGO_BAD);
    check_bios(dest);
    puts("C8 eGON layout, 65536-byte asset, CRC, opaque CLUT and BIOS screen passed");
    char bootinfo[SRGN_BOOTINFO_SIZE] = "platform=srgncity\nmodel=ArkEPassNext R0.6\nverbose=1\n";
    if (argc == 3) {
        unsigned len = read_file(argv[2], (uint8_t *)bootinfo, sizeof(bootinfo));
        assert(len && !bootinfo[len - 1]);
    }
    check_verbosity(bootinfo);
    check_maintenance();
    puts("Logo-only, static bootinfo, ASCII glyphs, shared scrolling cursor and window bounds passed");
    return 0;
}
