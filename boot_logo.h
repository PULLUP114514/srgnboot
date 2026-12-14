/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdint.h>

#define LOGO_PALETTE_ADDR 0x43a00c00UL
#define LOGO_FB_ADDR      0x43a01000UL
#define LOGO_COLORS       256u
#define PANEL_WIDTH       720u
#define PANEL_HEIGHT      1280u
#define LOGO_WIDTH        480u
#define LOGO_HEIGHT       480u
#define LOGO_X ((PANEL_WIDTH - LOGO_WIDTH) / 2u)
#define LOGO_Y ((PANEL_HEIGHT - LOGO_HEIGHT) / 2u)
#define LOGO_BYTES        (LOGO_COLORS * 4 + LOGO_WIDTH * LOGO_HEIGHT)
#define LOGO_GZIP_MAX     65536u

enum logo_source { LOGO_EMPTY, LOGO_CUSTOM, LOGO_BAD };
enum boot_ink { BACKGROUND, TEXT, TITLE, SBI_PENDING, LINUX_PENDING, USERSPACE_PENDING, BOOT_INKS };
struct boot_screen_colors { uint8_t index[BOOT_INKS]; };
#define BOOT_FOOTER_Y (PANEL_HEIGHT - 80u)
#define BOOT_FOOTER_OFFSET (BOOT_FOOTER_Y * PANEL_WIDTH)
#define BOOT_FOOTER_BYTES ((PANEL_HEIGHT - BOOT_FOOTER_Y) * PANEL_WIDTH)
#define BOOT_SEGMENT_WIDTH 162u
#define BOOT_SEGMENT_PITCH (BOOT_SEGMENT_WIDTH + 8u)
struct falcon_boot_info;
void boot_log_init(struct boot_screen_colors colors);
void boot_log_put(char ch);
void boot_screen_bootinfo(uint32_t *palette, struct boot_screen_colors colors, const char *info);
void boot_screen_touch(uint32_t *palette, struct boot_screen_colors colors, const char *signature);

enum logo_source boot_logo_unpack(const uint8_t *egon, unsigned expected_offset,
                                  unsigned limit, uint32_t *dest);
struct boot_screen_colors boot_screen_draw(uint32_t *palette, enum logo_source source,
                                          const char *model, unsigned dram_mib,
                                          const char *nand, const uint32_t sid[4]);
void boot_screen_status(uint32_t *palette, struct boot_screen_colors colors,
                        const char *message, const char *detail);
void boot_screen_handoff(uint32_t *palette, struct boot_screen_colors colors,
                         const struct falcon_boot_info *info, uint32_t sbi_entry);

void flash_screen_draw(uint32_t *palette, int usb, const char *model, const char *nand,
                       const uint32_t sid[4], const char *info);
void flash_screen_update(uint8_t *pixels, const char *name, unsigned base, unsigned pos,
                         unsigned received, unsigned durable, unsigned total, int result);
