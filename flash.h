/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "recovery/platform.h"

#define ERASE_BYTES 131072u
struct partition {
    const char *name;
    unsigned base, size;
};
extern const struct partition parts[6];
struct mailbox {
    char magic[8];
    u8 mode, flags;
    char ui[2];
    u32 sizes[3], bridge_size;
    u8 bridge_hash[32];
};
#define MAILBOX ((const struct mailbox *)0x40100000UL)
#define BRIDGE ((const u8 *)0x40110000UL)

int flash_begin(unsigned target, unsigned size);
int flash_data(const u8 *src, unsigned size);
int flash_end(void);
unsigned flash_durable(void);
int ota_run(void);
int dfu_run(unsigned flags);
void flash_screen(bool usb);
void flash_progress(const char *name, unsigned base, unsigned pos, unsigned received,
                    unsigned durable, unsigned total, int result);
