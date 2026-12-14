/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <string.h>
#include "boot_logo.h"
#include "payload.h"
#include "epass_chip.h"
#include "epass_font5x7.h"
#define BOOT_LOG_MOVE memmove
#define BOOT_LOG_FILL memset
#include "boot-console.h"

static uint32_t word(const uint8_t *p)
{
    uint32_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static bool unpack(const uint8_t *data, unsigned size, uint32_t *dest)
{
    if (!size || size > LOGO_GZIP_MAX ||
        falcon_gunzip(data, size, dest, LOGO_BYTES) != LOGO_BYTES)
        return false;
    for (unsigned i = 0; i < LOGO_COLORS; ++i)
        if ((dest[i] >> 24) != 0xff)
            return false;
    return true;
}

enum logo_source boot_logo_unpack(const uint8_t *egon, unsigned expected_offset,
                                  unsigned limit, uint32_t *dest)
{
    unsigned gzip_len = word(egon + 0x3c);
    unsigned total = word(egon + 0x10);
    if (gzip_len && gzip_len <= LOGO_GZIP_MAX && expected_offset <= limit &&
        gzip_len <= limit - expected_offset && total <= limit &&
        total == ((expected_offset + gzip_len + 1023u) & ~1023u) &&
        !memcmp(egon + 0x30, "SC8L", 4) && word(egon + 0x34) == expected_offset &&
        word(egon + 0x38) == limit && unpack(egon + expected_offset, gzip_len, dest))
        return LOGO_CUSTOM;
    return gzip_len ? LOGO_BAD : LOGO_EMPTY;
}

#define glyphs epass_font5x7

#define MARGIN 24u
#define CHAR_WIDTH 6u
#define LINE_HEIGHT BOOT_LOG_HEIGHT
#define TOUCH_Y (BOOT_LOG_TOP + 4 * LINE_HEIGHT)
#define PARAM_Y (TOUCH_Y + LINE_HEIGHT)
static unsigned fit_y;
static bool centered_logo;

_Static_assert(BOOT_LOG_TOP + BOOT_LOG_ROWS * LINE_HEIGHT == BOOT_FOOTER_Y,
               "scroll window must end at the footer");

static unsigned static_body_y(unsigned y, unsigned height)
{
    if (centered_logo && y < LOGO_Y + LOGO_HEIGHT && y + height > LOGO_Y)
        return LOGO_Y + LOGO_HEIGHT;
    return y;
}

/* Each later stage reveals its own strokes by replacing its private black index. */
static const uint32_t text_palette[BOOT_INKS] = {
    0xff000000, 0xffeeeeee, 0xffffe66b, 0xff000000, 0xff000000, 0xff000000
};

static unsigned color_distance(uint32_t a, uint32_t b)
{
    unsigned distance = 0;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        int delta = (int)((a >> shift) & 255) - (int)((b >> shift) & 255);
        distance += delta * delta;
    }
    return distance;
}

static struct boot_screen_colors reserve_text_colors(uint32_t *palette, uint8_t *pixels)
{
    unsigned used[LOGO_COLORS] = {0};
    bool reserved[LOGO_COLORS] = {0};
    bool replaced[LOGO_COLORS] = {0};
    unsigned slots[BOOT_INKS];
    struct boot_screen_colors colors;

    bool missing = false;
    for (unsigned i = 0; i < BOOT_INKS; ++i) {
        slots[i] = LOGO_COLORS;
        for (unsigned j = 0; j < LOGO_COLORS; ++j)
            if (!reserved[j] && palette[j] == text_palette[i]) {
                slots[i] = j;
                reserved[j] = true;
                break;
            }
        missing |= slots[i] == LOGO_COLORS;
    }

    if (missing) {
        for (unsigned i = 0; i < LOGO_WIDTH * LOGO_HEIGHT; ++i)
            ++used[pixels[i]];
    }

    for (unsigned i = 0; i < BOOT_INKS; ++i) {
        if (slots[i] != LOGO_COLORS)
            continue;
        unsigned slot = LOGO_COLORS;
        for (unsigned j = 0; j < LOGO_COLORS; ++j)
            if (!reserved[j] && (slot == LOGO_COLORS || used[j] < used[slot]))
                slot = j;
        slots[i] = slot;
        reserved[slot] = true;
        replaced[slot] = true;
    }

    /* Remap displaced logo colors before installing the reserved inks. */
    uint8_t remap[LOGO_COLORS];
    for (unsigned i = 0; i < LOGO_COLORS; ++i)
        remap[i] = i;
    bool remap_needed = false;
    for (unsigned i = 0; i < BOOT_INKS; ++i) {
        unsigned slot = slots[i];
        colors.index[i] = slot;
        if (replaced[slot] && used[slot]) {
            unsigned best = ~0u;
            for (unsigned j = 0; j < LOGO_COLORS; ++j) {
                if (replaced[j])
                    continue;
                unsigned distance = color_distance(palette[slot], palette[j]);
                if (distance < best) {
                    best = distance;
                    remap[slot] = j;
                }
            }
            remap_needed = true;
        }
        palette[slot] = text_palette[i];
    }
    if (remap_needed)
        for (unsigned i = 0; i < LOGO_WIDTH * LOGO_HEIGHT; ++i)
            pixels[i] = remap[pixels[i]];
    return colors;
}

static unsigned text(uint8_t *pixels, unsigned x, unsigned y, unsigned scale,
                     uint8_t color, const char *str)
{
    for (; *str && x + CHAR_WIDTH * scale <= PANEL_WIDTH; ++str, x += CHAR_WIDTH * scale) {
        unsigned glyph = (unsigned char)*str - '!';
        if (glyph >= sizeof(glyphs) / sizeof(glyphs[0]))
            continue;
        for (unsigned row = 0; row < 7 * scale; ++row) {
            uint8_t *line = pixels + (y + row) * PANEL_WIDTH + x;
            for (unsigned col = 0; col < 5; ++col)
                if (glyphs[glyph][col] & (1u << (row / scale)))
                    memset(line + col * scale, color, scale);
        }
    }
    return x;
}

static unsigned decimal(uint8_t *pixels, unsigned x, unsigned y, uint8_t color, unsigned value)
{
    char digits[11], *p = digits + sizeof(digits) - 1;
    *p = 0;
    do {
        *--p = '0' + value % 10;
        value /= 10;
    } while (value);
    return text(pixels, x, y, 2, color, p);
}

static void right_text(uint8_t *pixels, unsigned y, unsigned scale,
                       uint8_t color, const char *str)
{
    text(pixels, PANEL_WIDTH - MARGIN - strlen(str) * CHAR_WIDTH * scale,
         y, scale, color, str);
}

static void clear_screen(uint32_t *palette)
{
    for (unsigned i = 0; i < LOGO_COLORS; ++i)
        palette[i] = text_palette[BACKGROUND];
    memcpy(palette, text_palette, sizeof(text_palette));
    memset(palette + LOGO_COLORS, BACKGROUND, PANEL_WIDTH * PANEL_HEIGHT);
}

static void hardware_header(uint8_t *pixels, struct boot_screen_colors colors, const char *model,
                            unsigned dram_mib, const char *nand, const uint32_t sid[4])
{
    uint8_t title = colors.index[TITLE], body = colors.index[TEXT];
    unsigned x = text(pixels, MARGIN, 39, 5, title, "ePASS");
    text(pixels, x - 3 * CHAR_WIDTH, 24, 2, title, "next");
    text(pixels, x + CHAR_WIDTH * 2, 59, strlen(model) > 30 ? 1 : 2, title, model);
    right_text(pixels, 24, 3, body, "RHODES");
    right_text(pixels, 49, 2, body, "megatrends");
    right_text(pixels, BOOT_LOG_TOP, 2, body, "srgnboot v0.1");
    right_text(pixels, BOOT_LOG_TOP + LINE_HEIGHT, 2, body, "R.I.Eng.Dept 1097");

    x = text(pixels, MARGIN, 100, 2, body, "ddr: DDR2 ");
    x = decimal(pixels, x, 100, body, dram_mib);
    text(pixels, x, 100, 2, body, " MiB");
    x = text(pixels, MARGIN, 122, 2, body, "nand: ");
    text(pixels, x, 122, 2, body, nand);

    char serial[33];
    for (unsigned word = 0; word < 4; ++word)
        for (unsigned nibble = 0; nibble < 8; ++nibble)
            serial[word * 8 + nibble] = "0123456789ABCDEF"[(sid[word] >> (28 - 4 * nibble)) & 15];
    serial[32] = 0;
    unsigned id = sid[0] & 0xffff;
    char id_text[] = " (0x0000)";
    memcpy(id_text + 4, serial + 4, 4);
    x = text(pixels, MARGIN, BOOT_LOG_TOP, 2, body, "chip: ");
    x = text(pixels, x, BOOT_LOG_TOP, 2, body, epass_chip_name(id));
    text(pixels, x, BOOT_LOG_TOP, 2, body, id_text);
    x = text(pixels, MARGIN, 144, 2, body, "SoC efuse: ");
    text(pixels, x, 144, 2, body, serial);
}

struct boot_screen_colors boot_screen_draw(uint32_t *palette, enum logo_source source,
                                          const char *model, unsigned dram_mib,
                                          const char *nand, const uint32_t sid[4])
{
    uint8_t *pixels = (void *)(palette + LOGO_COLORS);
    struct boot_screen_colors colors = {{0, 1, 2, 3, 4, 5}};
    centered_logo = source == LOGO_CUSTOM;
    fit_y = PARAM_Y;
    if (source == LOGO_CUSTOM) {
        colors = reserve_text_colors(palette, pixels);
        /* The centered destination begins beyond the unpack buffer, so rows can
         * be copied in place before clearing the unused framebuffer. */
        _Static_assert(LOGO_Y * PANEL_WIDTH + LOGO_X >= LOGO_WIDTH * LOGO_HEIGHT,
                       "unpacked Logo must not overlap its centered destination");
        for (unsigned y = 0; y < LOGO_HEIGHT; ++y) {
            uint8_t *row = pixels + (LOGO_Y + y) * PANEL_WIDTH;
            memcpy(row + LOGO_X, pixels + y * LOGO_WIDTH, LOGO_WIDTH);
            memset(row, colors.index[BACKGROUND], LOGO_X);
            memset(row + LOGO_X + LOGO_WIDTH, colors.index[BACKGROUND],
                   PANEL_WIDTH - LOGO_X - LOGO_WIDTH);
        }
        memset(pixels, colors.index[BACKGROUND], LOGO_Y * PANEL_WIDTH);
        memset(pixels + (LOGO_Y + LOGO_HEIGHT) * PANEL_WIDTH, colors.index[BACKGROUND],
               (PANEL_HEIGHT - LOGO_Y - LOGO_HEIGHT) * PANEL_WIDTH);
    } else {
        clear_screen(palette);
    }
    uint8_t title = colors.index[TITLE], body = colors.index[TEXT];
    if (!falcon_verbose) {
        if (source != LOGO_CUSTOM)
            text(pixels, (PANEL_WIDTH - 10 * CHAR_WIDTH * 4) / 2,
                 PANEL_HEIGHT / 2 - 14, 4, title, "ePASS next");
        return colors;
    }

    hardware_header(pixels, colors, model, dram_mib, nand, sid);

    memset(pixels + BOOT_FOOTER_OFFSET, colors.index[BACKGROUND], BOOT_FOOTER_BYTES);
    const char *names[] = {"srgnboot", "OpenSBI", "Linux", "userspace"};
    const char *messages[] = {"Loading FIT", "Runtime ready", "Kernel online", "Init loaded"};
    const uint8_t inks[] = {title, colors.index[SBI_PENDING], colors.index[LINUX_PENDING],
                            colors.index[USERSPACE_PENDING]};
    for (unsigned i = 0; i < sizeof(inks); ++i) {
        unsigned left = MARGIN + BOOT_SEGMENT_PITCH * i;
        text(pixels, left, BOOT_FOOTER_Y + 4, 2, inks[i], names[i]);
        text(pixels, left, BOOT_FOOTER_Y + 24, 2, inks[i], messages[i]);
        for (unsigned row = 48; row < 54; ++row)
            memset(pixels + (BOOT_FOOTER_Y + row) * PANEL_WIDTH + left,
                   inks[i], i == 0 ? BOOT_SEGMENT_WIDTH / 2 : BOOT_SEGMENT_WIDTH);
        memset(pixels + (BOOT_FOOTER_Y + 55) * PANEL_WIDTH + left, body, BOOT_SEGMENT_WIDTH);
    }
    return colors;
}

void boot_log_init(struct boot_screen_colors colors)
{
    struct boot_console *con = (void *)BOOT_LOG_ADDR;
    con->row = (PARAM_Y - BOOT_LOG_TOP) / LINE_HEIGHT;
    con->col = con->carriage_return = 0;
    con->bg = colors.index[BACKGROUND];
    con->fg = colors.index[TEXT];
    memcpy(con->glyph, glyphs, sizeof(glyphs));
}

void boot_log_put(char ch)
{
    boot_console_put((void *)BOOT_LOG_ADDR, (void *)BOOT_LOG_PIXELS, ch);
}

void boot_screen_bootinfo(uint32_t *palette, struct boot_screen_colors colors, const char *info)
{
    uint8_t *pixels = (void *)(palette + LOGO_COLORS);
    unsigned x = MARGIN, y = PARAM_Y;
    for (; *info; ++info) {
        if (*info == '\r')
            continue;
        if (*info == '\n' || x + 2 * CHAR_WIDTH > PANEL_WIDTH - MARGIN) {
            x = MARGIN;
            y = static_body_y(y + LINE_HEIGHT, 14);
            if (y + 54 + 3 * LINE_HEIGHT > BOOT_FOOTER_Y)
                break;
            if (*info == '\n')
                continue;
        }
        const char cell[] = {*info, 0};
        x = text(pixels, x, y, 2, colors.index[TEXT], cell);
    }
    fit_y = static_body_y(y + (x == MARGIN ? 0 : LINE_HEIGHT), LINE_HEIGHT + 14);
}

static unsigned next_log_line(void)
{
    struct boot_console *con = (void *)BOOT_LOG_ADDR;
    if (con->col)
        boot_log_put('\n');
    boot_log_put(' ');
    unsigned y = BOOT_LOG_TOP + con->row * LINE_HEIGHT;
    boot_log_put('\n');
    return y;
}

void boot_screen_touch(uint32_t *palette, struct boot_screen_colors colors, const char *signature)
{
    uint8_t *pixels = (void *)(palette + LOGO_COLORS);
    uint8_t body = colors.index[TEXT];
    unsigned y = falcon_verbose == 2 ? next_log_line() : TOUCH_Y;
    unsigned x = text(pixels, MARGIN, y, 2, body, "Touch: ");
    if (!signature) {
        text(pixels, x, y, 2, body, "unavailable");
        return;
    }
    char chip_id[9];
    memcpy(chip_id, signature, sizeof(chip_id) - 1);
    chip_id[sizeof(chip_id) - 1] = '\0';
    x = text(pixels, x, y, 2, body, chip_id);
    x = text(pixels, x, y, 2, body, "  UID: ");
    text(pixels, x, y, 2, body, signature + sizeof(chip_id) - 1);
}

void boot_screen_handoff(uint32_t *palette, struct boot_screen_colors colors,
                         const struct falcon_boot_info *info, uint32_t sbi_entry)
{
    uint8_t *pixels = (void *)(palette + LOGO_COLORS);
    uint8_t body = colors.index[TEXT];
    unsigned y = falcon_verbose == 2 ? next_log_line() : fit_y;
    unsigned x = text(pixels, MARGIN, y, 2, body, "FIT: DT ");
    x = decimal(pixels, x, y, body, (info->dt_fit_bytes + 1023) / 1024);
    x = text(pixels, x, y, 2, body, " KiB  OpenSBI ");
    x = decimal(pixels, x, y, body, (info->sbi_fit_bytes + 1023) / 1024);
    x = text(pixels, x, y, 2, body, " KiB  kernel ");
    x = decimal(pixels, x, y, body, (info->kernel_fit_bytes + 1023) / 1024);
    text(pixels, x, y, 2, body, " KiB");

    char address[] = "(0x00000000)";
    for (unsigned i = 0; i < 8; ++i)
        address[3 + i] = "0123456789ABCDEF"[(sbi_entry >> (28 - 4 * i)) & 15];
    y = falcon_verbose == 2 ? next_log_line() : y + LINE_HEIGHT;
    x = text(pixels, MARGIN, y, 2, body, "Jump to OpenSBI ");
    text(pixels, x, y, 2, body, address);

    for (unsigned row = 24; row < 38; ++row)
        memset(pixels + (BOOT_FOOTER_Y + row) * PANEL_WIDTH + MARGIN,
               colors.index[BACKGROUND], BOOT_SEGMENT_WIDTH);
    text(pixels, MARGIN, BOOT_FOOTER_Y + 24, 2, colors.index[TITLE], "FIT loaded");
    for (unsigned row = 48; row < 54; ++row)
        memset(pixels + (BOOT_FOOTER_Y + row) * PANEL_WIDTH + MARGIN + BOOT_SEGMENT_WIDTH / 2,
               colors.index[TITLE], BOOT_SEGMENT_WIDTH / 2);
}

void boot_screen_status(uint32_t *palette, struct boot_screen_colors colors,
                        const char *message, const char *detail)
{
    uint8_t *pixels = (void *)(palette + LOGO_COLORS);
    unsigned top = static_body_y(fit_y + 54, 2 * LINE_HEIGHT);
    memset(pixels + top * PANEL_WIDTH, colors.index[BACKGROUND],
           PANEL_WIDTH * 2 * LINE_HEIGHT);
    text(pixels, MARGIN, top + 4, 2, colors.index[TEXT], message);
    if (detail)
        text(pixels, MARGIN, top + 4 + LINE_HEIGHT, 2, colors.index[TEXT], detail);
}

enum { FLASH_TOP = 948, FLASH_ERROR = BOOT_INKS };

void flash_screen_draw(uint32_t *palette, int usb, const char *model, const char *nand,
                       const uint32_t sid[4], const char *info)
{
    uint8_t *pixels = (void *)(palette + LOGO_COLORS);
    struct boot_screen_colors colors = {{BACKGROUND, TEXT, TITLE}};
    clear_screen(palette);
    palette[FLASH_ERROR] = 0xffff786a;
    hardware_header(pixels, colors, model, 64, nand, sid);
    centered_logo = false;
    text(pixels, MARGIN, TOUCH_Y, 2, TITLE, usb ? "maintenance: USB DFU" : "maintenance: Wireless OTA");
    boot_screen_bootinfo(palette, colors, info);
    flash_screen_update(pixels, "Waiting for host", 0, 0, 0, 0, 0, 0);
}

void flash_screen_update(uint8_t *pixels, const char *name, unsigned base, unsigned pos,
                         unsigned received, unsigned durable, unsigned total, int result)
{
    memset(pixels + FLASH_TOP * PANEL_WIDTH, BACKGROUND, (PANEL_HEIGHT - FLASH_TOP) * PANEL_WIDTH);
    uint8_t ink = result < 0 ? FLASH_ERROR : TITLE;
    unsigned percent = total ? (uint64_t)received * 100 / total : 0;
    if (!result && percent == 100)
        percent = 99;
    memset(pixels + 540 * PANEL_WIDTH, BACKGROUND, 180 * PANEL_WIDTH);
    if (total) {
        char value[5] = "   %";
        unsigned start = 3, number = percent;
        do {
            value[--start] = '0' + number % 10;
            number /= 10;
        } while (number);
        unsigned width = ((4 - start) * CHAR_WIDTH - 1) * 14;
        text(pixels, (PANEL_WIDTH - width) / 2, 550, 14, ink, value + start);
        unsigned label = (strlen(name) * CHAR_WIDTH - 1) * 4;
        text(pixels, (PANEL_WIDTH - label) / 2, 686, 4, TEXT, name);
        text(pixels, MARGIN, FLASH_TOP, 3, ink, "Image details");
        text(pixels, MARGIN, FLASH_TOP + 58, 2, TEXT, "Received");
        unsigned x = decimal(pixels, 192, FLASH_TOP + 58, TEXT, received);
        x = text(pixels, x, FLASH_TOP + 58, 2, TEXT, " / ");
        x = decimal(pixels, x, FLASH_TOP + 58, TEXT, total);
        text(pixels, x, FLASH_TOP + 58, 2, TEXT, " bytes");
        text(pixels, MARGIN, FLASH_TOP + 80, 2, TEXT, "Written");
        x = decimal(pixels, 192, FLASH_TOP + 80, TEXT, durable);
        text(pixels, x, FLASH_TOP + 80, 2, TEXT, " bytes");
        for (unsigned i = 0; i < 2; ++i) {
            char hex[] = "0x00000000";
            unsigned value = i ? pos : base;
            for (unsigned j = 0; j < 8; ++j)
                hex[9-j] = "0123456789ABCDEF"[(value >> (4*j)) & 15];
            unsigned y = FLASH_TOP + 124 + i * LINE_HEIGHT;
            text(pixels, MARGIN, y, 2, TEXT, i ? "Last byte" : "Start");
            text(pixels, 192, y, 2, TEXT, !base || (i && !durable) ? "--" : hex);
        }
    } else {
        unsigned label = (strlen(name) * CHAR_WIDTH - 1) * 4;
        text(pixels, (PANEL_WIDTH - label) / 2, 626, 4, ink, name);
    }
    const char *state = result < 0 ? "Failed" : result > 0 ? "Verified" :
                        !total ? "Waiting" : received == total ? "Finalizing" : "Receiving";
    text(pixels, MARGIN, BOOT_FOOTER_Y + 4, 2, ink, state);
    text(pixels, MARGIN, BOOT_FOOTER_Y + 24, 2, TEXT,
         result < 0 ? "Restart the update" : "Keep power connected");
    if (total)
        right_text(pixels, BOOT_FOOTER_Y + 4, 2, ink, name);
    unsigned fill = 4 * BOOT_SEGMENT_WIDTH * percent / 100;
    for (unsigned i = 0; i < 4; ++i) {
        unsigned left = MARGIN + BOOT_SEGMENT_PITCH * i;
        unsigned width = fill < BOOT_SEGMENT_WIDTH ? fill : BOOT_SEGMENT_WIDTH;
        for (unsigned row = 48; row < 54; ++row)
            memset(pixels + (BOOT_FOOTER_Y + row) * PANEL_WIDTH + left, ink, width);
        memset(pixels + (BOOT_FOOTER_Y + 55) * PANEL_WIDTH + left, TEXT, BOOT_SEGMENT_WIDTH);
        fill -= width;
    }
}
