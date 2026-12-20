/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <stdbool.h>

#define INFLATE_ARENA 0x42a00000UL
#define INFLATE_ARENA_SIZE 0x10000u
#define FALCON_SBI_ADDR 0x40000000UL
#define FALCON_KERNEL_ADDR 0x40200000UL
#define FALCON_DTB_ADDR 0x42000000UL

#define SRGN_BOOTINFO_SIZE 768
extern const char srgn_bootinfo[SRGN_BOOTINFO_SIZE];
extern unsigned falcon_verbose;
int falcon_read_identity(const char *bootinfo);
bool FalconSelectChargeBoot(bool bmc_boot);
const char *falcon_model(void);
struct falcon_boot_info {
    unsigned dt_fit_bytes, sbi_fit_bytes, kernel_fit_bytes;
    bool display_active;
};
int falcon_load(bool boot_display, struct falcon_boot_info *info);
void *falcon_fast_console_tree(void);
void falcon_prefetch_kernel(void);
int falcon_gunzip(const void *src, unsigned length, void *dest, unsigned capacity);
void falcon_fit_error(unsigned base, unsigned offset, int error);
void falcon_payload_mark(const char *name);
void falcon_boot_sbi(unsigned long next_addr, unsigned long dtb) __attribute__((noreturn));
void falcon_fail(const char *stage, int rc) __attribute__((noreturn));
