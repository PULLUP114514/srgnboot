/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "recovery/platform.h"
#include "recovery/panel.h"
#include "nand.h"
#include "payload.h"
#include "maintenance.h"
#include "flash.h"
#include "boot_logo.h"
#include "touch-io.h"
#include "touch.h"
#include "touch-meta.h"
#ifdef SRGNBOOT_QC_DDR
#include "ch32_flash.h"
#endif
#include <libfdt.h>
#include <string.h>

#define CCU_BASE 0x02001000UL
#define UART3 0x02500c00UL
#define SID_CHIP_ID 0x03006200UL
#define MBUS_VE_CFG0 (0x03102000UL + 0x210 + 4 * 0x10)
#define MBUS_QOS_HIGHEST (3U << 2)
#define SBI_SCRATCH_NO_BOOT_PRINTS BIT(0)
extern const u8 __logo_append[], __stack_bottom[];
static u64 entry_ticks;
static bool display_ready;
static struct boot_screen_colors screen_colors;
static bool log_active;
static char early_log[192];
static unsigned early_len;

static void uart_divisor(unsigned divisor)
{
    writel(0x83, UART3 + 0x0c);
    writel(divisor, UART3);
    writel(0, UART3 + 0x04);
    writel(3, UART3 + 0x0c);
}

static void uart_init(void)
{
    setbits_le32(CCU_BASE + 0x90c, 0x00080008);
    clrsetbits_le32(0x02000124, 0xff, 0x55);
    uart_divisor(13);
    writel(7, UART3 + 0x08);
}

static void putc_uart(char c)
{
    while (!(readl(UART3 + 0x14) & BIT(5)))
        ;
    writel(c, UART3);
    if (log_active) {
        boot_log_put(c);
        if (c == '\n')
            cache_publish();
    } else if (early_len < sizeof(early_log)) {
        early_log[early_len++] = c;
    }
}

static void puts_uart(const char *s)
{
    while (*s)
        putc_uart(*s++);
}

static void number_uart(ulong number, unsigned base)
{
    char digits[24];
    unsigned i = 0;

    do {
        digits[i++] = "0123456789abcdef"[number % base];
        number /= base;
    } while (number);
    while (i)
        putc_uart(digits[--i]);
}

void falcon_payload_mark(const char *name)
{
    u64 us = (counter_ticks() - entry_ticks) / 24;
    puts_uart("FALCON ");
    puts_uart(name);
    puts_uart(" us=");
    number_uart(us, 10);
    puts_uart("\r\n");
}

static void halt(void) __attribute__((noreturn));
static void halt(void)
{
    for (;;)
        __asm__ volatile("wfi");
}

/* Keep load-failed stage codes stable and report the underlying NAND fault. */
void falcon_fit_error(unsigned base, unsigned offset, int error)
{
    puts_uart("FALCON FIT base=0x");
    number_uart(base, 16);
    puts_uart(" offset=0x");
    number_uart(offset, 16);
    if (nand_read_page() != ~0U) {
        puts_uart(" page=");
        number_uart(nand_read_page(), 10);
    }
    puts_uart(" NAND rc=");
    if (error < 0)
        putc_uart('-');
    number_uart(error < 0 ? -(long)error : error, 10);
    puts_uart("\r\n");
}

void falcon_fail(const char *stage, int error)
{
    falcon_payload_mark(stage);
    puts_uart("FALCON failed rc=");
    if (error < 0)
        putc_uart('-');
    number_uart(error < 0 ? -(long)error : error, 10);
    puts_uart("\r\n");
    halt();
}

void falcon_trap(ulong cause, ulong pc, ulong value)
{
    puts_uart("FALCON trap cause=");
    number_uart(cause, 16);
    puts_uart(" pc=");
    number_uart(pc, 16);
    puts_uart(" value=");
    number_uart(value, 16);
    puts_uart("\r\n");
    halt();
}

static void cache_enable(void)
{
    __asm__ volatile("csrs 0x7c0,%0\n"
                     "csrw 0x7c2,%1\n"
                     "csrw 0x7c1,%2\n"
                     "csrw 0x7c5,%3"
                     :: "r"(0x638000UL), "r"(0x70013UL),
                        "r"(0x11ffUL), "r"(0x16e30cUL) : "memory");
}

void cache_publish(void)
{
    /* C906 dcache.ciall + sync.i publish DDR writes to DE2 and the next stage. */
    __asm__ volatile(".long 0x0030000b\n.long 0x01a0000b\nfence.i" ::: "memory");
}

void falcon_touch_status(const char *message, const char *detail)
{
    falcon_payload_mark(message);
    if (log_active) {
        if (detail) {
            puts_uart(detail);
            puts_uart("\r\n");
        }
    } else if (display_ready && falcon_verbose) {
        boot_screen_status((void *)LOGO_PALETTE_ADDR, screen_colors, message, detail);
        cache_publish();
    }
}

void falcon_boot_sbi(ulong next_addr, ulong dtb)
{
    const struct {
        ulong magic, version, next_addr, next_mode, options, boot_hart;
    } fw = { 0x4942534f, 2, next_addr, 1,
             next_addr == FALCON_KERNEL_ADDR && !log_active ? SBI_SCRATCH_NO_BOOT_PRINTS : 0, 0 };
    typedef void (*sbi_entry)(ulong, ulong, const void *);
    const volatile ulong *p = (const volatile ulong *)__stack_bottom;
    extern const u8 __stack_top[];
    while ((uintptr_t)p < (uintptr_t)__stack_top && *p == ~0UL)
        ++p;
    if ((uintptr_t)p == (uintptr_t)__stack_bottom)
        falcon_fail("stack-exhausted", -1);
    puts_uart("FALCON stack high-water bytes=");
    number_uart((uintptr_t)__stack_top - (uintptr_t)p, 10);
    puts_uart("\r\n");
    cache_publish();
    falcon_payload_mark("opensbi");
    ((sbi_entry)FALCON_SBI_ADDR)(0, dtb, &fw);
    falcon_fail("opensbi-returned", -1);
}

static ulong try_dram_init(void)
{
    clrsetbits_le32(CCU_BASE, 0xff << 8, 0x29 << 8);
    return epass_enable_periph_pll() ? recovery_dram_init() : 0;
}

static ulong dram_init(void)
{
    ulong size = try_dram_init();
    if (size != 64UL * 1024 * 1024)
        falcon_fail("dram-failed", -1);
    return size;
}

void falcon_dram_for_fel(void)
{
    /* The FEL DRAM entry bypasses normal BSS initialization. */
    log_active = false;
    early_len = sizeof(early_log);
    uart_init();
#ifdef SRGNBOOT_QC_DDR
    if (readl(0x20050) == 0x5143544b) {
        ulong mxstatus, mhint;
        /* The WCH single-wire pulse widths include GPIO/instruction latency.
         * Cached SRAM at PLL_CPU / 2 (504 MHz) matches the R0.5 bridge. */
        u32 riscv_clock = readl(CCU_BASE + 0xd00);
        clrsetbits_le32(CCU_BASE + 0xd00, (7u << 24) | 31u, (5u << 24) | 1u);
        __asm__ volatile("csrr %0, 0x7c0\ncsrr %1, 0x7c5" : "=r"(mxstatus), "=r"(mhint));
        cache_enable();
        unsigned rc=ch32_start_ram((const uint32_t *)0x41000000UL,readl(0x20054),
                                   (struct ch32_ram_diagnostic *)0x41002040UL);
        if (!rc && !falcon_touch_ram_ready((uint8_t *)0x41002000UL)) rc=8;
        cache_publish();
        __asm__ volatile("csrw 0x7c1, zero\ncsrw 0x7c0, %0\ncsrw 0x7c5, %1\nfence.i"
                         :: "r"(mxstatus), "r"(mhint) : "memory");
        writel(riscv_clock, CCU_BASE + 0xd00);
        writel(rc,0x20054);
        writel(0x544b444e,0x20050);
        return;
    }
    /* Reserved eGON header words are visible to FEL even without working DDR. */
    ulong size = try_dram_init();
    writel(size, 0x20044);
    writel(0x51434452, 0x20040);
#else
    entry_ticks = counter_ticks();
    dram_init();
    falcon_payload_mark("fel-ddr-ready");
#endif
}

static void read_sid(u32 sid[4])
{
    for (unsigned i = 0; i < 4; ++i)
        sid[i] = readl(SID_CHIP_ID + i * sizeof(sid[0]));
}

static bool start_display(unsigned dram_mib, bool live)
{
    const uintptr_t egon = 0x20000;
    u32 *palette = (void *)LOGO_PALETTE_ADDR;
    enum logo_source source = boot_logo_unpack((const void *)egon, (uintptr_t)__logo_append - egon,
                                               (uintptr_t)__stack_bottom - egon, palette);
    u32 sid[4];
    read_sid(sid);
    screen_colors = boot_screen_draw(palette, source, falcon_model(), dram_mib,
                                     falcon_nand_model(), sid);
    if (falcon_verbose == 1)
        boot_screen_bootinfo(palette, screen_colors, srgn_bootinfo);
    if (falcon_verbose == 2) {
        boot_log_init(screen_colors);
        log_active = true;
        puts_uart(srgn_bootinfo);
        size_t len = strlen(srgn_bootinfo);
        if (len && srgn_bootinfo[len - 1] != '\n')
            puts_uart("\r\n");
        for (unsigned i = 0; i < early_len; ++i)
            boot_log_put(early_log[i]);
    }
    falcon_payload_mark(source == LOGO_CUSTOM ? "logo-custom-c8" :
                        source == LOGO_BAD ? "logo-bad-bios-c8" : "logo-bios-c8");
    cache_publish();
    if (live && ChargeHandoff(LOGO_FB_ADDR, palette)) {
        falcon_prefetch_kernel();
    } else if (!epass_panel_start_c8(LOGO_FB_ADDR, palette, falcon_prefetch_kernel)) {
        log_active = false;
        falcon_payload_mark("panel-failed");
        return false;
    }
    falcon_payload_mark("backlight");
    return true;
}

void falcon_main(u64 start, unsigned entry_mode)
{
    entry_ticks = start;
    uart_init();
#ifdef SRGNBOOT_QC_DDR
    if (entry_mode == 2) {
        /* Raise CPU clock from 24 MHz HOSC to PLL_CPU / 2 (504 MHz) for fast gunzip/boot. */
        clrsetbits_le32(CCU_BASE + 0xd00, (7u << 24) | 31u, (5u << 24) | 1u);
        cache_enable();
        if (readl(0x20058) == 0x5143475au) {
            unsigned gz_len = readl(0x2005c);
            if (!gz_len || gz_len > (8u << 20))
                falcon_fail("qc-kernel-size", -1);
            if (falcon_gunzip((const void *)0x43800000UL, gz_len,
                              (void *)FALCON_KERNEL_ADDR, 30u << 20) <= 0)
                falcon_fail("qc-kernel-gunzip", -1);
        }
        falcon_boot_sbi(FALCON_KERNEL_ADDR, FALCON_DTB_ADDR);
    }
#endif
#ifdef SRGNBOOT_PACKED
    if (!entry_mode)
        dram_init();
    cache_enable();
    extern u8 __packed[], __late[], __late_end[], __late_bss[], __late_bss_end[];
    unsigned bytes = *(const u32 *)__packed;
    unsigned size = __late_end - __late;
    if (bytes > (unsigned)(__logo_append - __packed - 4) ||
        falcon_gunzip(__packed + 4, bytes, __late, size) != (int)size)
        falcon_fail("unpack", -1);
    memset(__late_bss, 0, __late_bss_end - __late_bss);
    cache_publish();
    if (entry_mode == 1)
        falcon_fail("dfu", maintenance_run(true));
#endif
#ifdef SRGNBOOT_QC_DDR
    /* QC runs only via FEL; keep the normal NAND/display path out of its SRAM image. */
    falcon_fail("qc-entry", -1);
#endif
    falcon_payload_mark("entry");
    unsigned dram_mib = 64;
    falcon_payload_mark("ddr");

    /* SPI-NAND BROM stamps the media nibble, including for backup copies.
     * A direct FEL write keeps the packaged zero; its ESP SPI slave is paused. */
    bool bmc_boot = (*(volatile u8 *)0x20028 & 0xf) == 4;
    if (bmc_boot) {
        int rc = falcon_ota_boot();
        if (rc)
            falcon_fail("ota-failed", rc);
    }
    int rc = falcon_read_identity(srgn_bootinfo);
    if (rc)
        falcon_fail("bootinfo-failed", rc);
    bool charging = FalconSelectChargeBoot(bmc_boot), live = false;
    if (charging) {
        /* FEL can leave the core on the 24 MHz oscillator. Use the already
         * locked PERIPH0 / 2 for rendering in that case only. */
        u32 clock = readl(CCU_BASE + 0xd00);
        if (!(clock & (7u << 24)))
            clrsetbits_le32(CCU_BASE + 0xd00, (7u << 24) | 31u, (4u << 24) | 1u);
        /* Only the animation object uses floating point. Restore FS before SBI. */
        ulong status;
        __asm__ volatile("csrrs %0, mstatus, %1\ncsrw 0x003, zero"
                         : "=r"(status) : "r"(3UL << 13) : "memory");
        bool irqDrained = RunChargeMode(&live);
        __asm__ volatile("csrw mstatus, %0" :: "r"(status) : "memory");
        if (!(clock & (7u << 24)))
            writel(clock, CCU_BASE + 0xd00);
        if (!irqDrained) {
            falcon_report_boot_screen(false);
            falcon_fail("charge-tcon-irq", -1);
        }
        falcon_payload_mark("charge-to-boot");
    }
    rc = falcon_nand_init();
    if (rc) {
        if (charging)
            falcon_report_boot_screen(false);
        falcon_fail("nand-init-failed", rc);
    }
    falcon_payload_mark("nand-quad");
    display_ready = start_display(dram_mib, live);
    if (bmc_boot) {
        /* Retry the charge handoff in this SPL. Do not start touch updates
         * or Linux under an unconfirmed charge power-off deadline. */
        rc = falcon_report_boot_screen(display_ready);
        for (unsigned retry = 1; charging && rc && retry < 8; ++retry) {
            mdelay(50);
            rc = falcon_report_boot_screen(display_ready);
        }
        if (charging && rc)
            falcon_fail("charge-handoff", rc);
        if (rc)
            falcon_payload_mark("bmc-screen-unacknowledged");
    }
    int touch_rc = bmc_boot ? falcon_touch_check((void *)0x41000000UL) : -1;
    struct falcon_boot_info info;
    rc = falcon_load(display_ready, &info);
    if (rc)
        falcon_fail("load-failed", rc);
    void *fdt = (void *)FALCON_DTB_ADDR;
    int node = fdt_path_offset(fdt, "/chosen");
    fdt32_t touch_state[] = { cpu_to_fdt32(FR4_VERSION), cpu_to_fdt32(touch_actual),
                              cpu_to_fdt32(touch_rc != 0) };
    fdt_setprop(fdt, node, "srgn,touch-version", touch_state, sizeof(touch_state));
    char touch_signature[TOUCH_SIGNATURE_HEX_SIZE];
    falcon_touch_bus_init();
    bool touch_identified = falcon_touch_read_signature(touch_signature);
    if (touch_identified) {
        void *dt = (void *)FALCON_DTB_ADDR;
        int chosen = fdt_path_offset(dt, "/chosen");
        if (fdt_setprop_string(dt, chosen, "srgn,touch-signature", touch_signature))
            falcon_payload_mark("touch-signature-handoff-skipped");
    }
    if (info.display_active && falcon_verbose)
        boot_screen_touch((void *)LOGO_PALETTE_ADDR, screen_colors,
                          touch_identified ? touch_signature : NULL);
    /* D1s MBUS port 4 serves the VE. Only CFG0[3:2] sets its QoS class. */
    setbits_le32(MBUS_VE_CFG0, MBUS_QOS_HIGHEST);
    void *fast = bmc_boot ? falcon_fast_console_tree() : NULL;
    u32 lsr;
    if (fast && !readl_poll_timeout(UART3 + 0x14, lsr, lsr & BIT(6), 10000)) {
        int state = falcon_fast_uart();
        if (state > 0) {
            uart_divisor(3);
            memcpy((void *)FALCON_DTB_ADDR, fast, fdt_totalsize(fast));
            falcon_payload_mark("uart-500000");
        } else if (state < 0) {
            /* Same D1 soft reset as OpenSBI. BROM starts a new BMC boot epoch. */
            writel(0x16aa0000, 0x020500b8UL);
            writel(0x16aa0001, 0x020500a8UL);
            halt();
        }
    }
    log_active = log_active && info.display_active;
    if (info.display_active && falcon_verbose) {
        void *dt = (void *)FALCON_DTB_ADDR;
        int fb = fdt_path_offset(dt, "/chosen/framebuffer@43a01000");
        if (log_active && fdt_setprop_inplace_u32(dt, fb, "srgn,boot-console-v1", 0x43a00000))
            log_active = false;
        const fdt32_t progress[] = {
            cpu_to_fdt32(BOOT_FOOTER_OFFSET), cpu_to_fdt32(BOOT_FOOTER_BYTES),
            cpu_to_fdt32(screen_colors.index[SBI_PENDING]),
            cpu_to_fdt32(screen_colors.index[LINUX_PENDING]),
            cpu_to_fdt32(screen_colors.index[TITLE]),
        };
        fdt32_t userspace = cpu_to_fdt32(screen_colors.index[USERSPACE_PENDING]);
        if (fdt_setprop_inplace(dt, fb, "srgn,boot-progress", progress, sizeof(progress)) ||
            fdt_setprop_inplace(dt, fb, "srgn,userspace-ink", &userspace, sizeof(userspace)))
            falcon_payload_mark("progress-handoff-skipped");
        boot_screen_handoff((void *)LOGO_PALETTE_ADDR, screen_colors, &info, FALCON_SBI_ADDR);
    }
    falcon_boot_sbi(FALCON_KERNEL_ADDR, FALCON_DTB_ADDR);
}

#ifdef SRGNBOOT_PACKED
void flash_screen(bool usb)
{
    u32 sid[4], *palette = (void *)LOGO_PALETTE_ADDR;
    read_sid(sid);
    const char *info = usb ? "platform=srgncity\nsource=FEL" : srgn_bootinfo;
    if (falcon_read_identity(info)) {
        info = "platform=srgncity";
        falcon_read_identity(info);
    }
    flash_screen_draw(palette, usb, falcon_model(), falcon_nand_model() ?: "unavailable", sid, info);
    cache_publish();
    epass_panel_start_c8(LOGO_FB_ADDR, palette, NULL);
}

void flash_progress(const char *name, unsigned base, unsigned pos, unsigned received,
                    unsigned durable, unsigned total, int result)
{
    flash_screen_update((void *)LOGO_FB_ADDR, name, base, pos, received, durable, total, result);
    cache_publish();
}

void maintenance_finish(unsigned flags)
{
    cache_publish();
    if (flags & 16) {
        puts_uart("\002EPASS-DFU-NEXT\003");
        mdelay(150);
        ((void (*)(void))0x40110008UL)();
    }
    if (!(flags & 8)) {
        writel(0x4d53544d, 0x0709011c);
        writel(0x16aa0000, 0x020500b8UL);
        writel(0x16aa0001, 0x020500a8UL);
        halt();
    }
    for (unsigned i = 0; i < 3; ++i) {
        puts_uart("\002EPASS-DFU-DONE\003");
        mdelay(1200);
    }
    halt();
}
#endif
