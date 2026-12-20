// SPDX-License-Identifier: GPL-2.0-or-later
#include <assert.h>
#define SRGNBOOT_C8 1
#include "recovery/platform.h"

static u32 reg[0x3400 / 4 + 256], tcon, pwm, gpio[12];
static u64 ticks;
static unsigned scans, colors;
static bool stalled;
static u32 *Register(uintptr_t addr);
static void Write(u32 value, uintptr_t addr);

#undef readl
#undef writel
#undef setbits_le32
#undef clrbits_le32
#define readl(a) (*(volatile u32 *)Register((uintptr_t)(a)))
#define writel(v,a) Write((v),(uintptr_t)(a))
#define setbits_le32(a,b) writel(readl(a) | (b), a)
#define clrbits_le32(a,b) writel(readl(a) & ~(b), a)
#define counter_ticks() (ticks += 24000)
#define udelay(us) ((void)(us))
#define mdelay(ms) ((void)(ms))
#include "recovery/display.c"

static u32 *Register(uintptr_t addr)
{
    if (addr == (uintptr_t)D1_TCON_LCD0_BASE + TCON_GINT0) return &tcon;
    if (addr == (uintptr_t)D1_PWM_BASE + PWM_ENABLE) return &pwm;
    if (addr >= (uintptr_t)PIO_PORT(6) && addr < (uintptr_t)PIO_PORT(6) + 0x30)
        return &gpio[(addr - (uintptr_t)PIO_PORT(6)) / 4];
    assert(addr >= (uintptr_t)D1_MIXER0_BASE && addr < (uintptr_t)D1_MIXER0_BASE + sizeof(reg));
    return &reg[(addr - (uintptr_t)D1_MIXER0_BASE) / 4];
}

static void Write(u32 value, uintptr_t addr)
{
    u32 *r = Register(addr);
    if (r == &tcon) {
        assert(value == 0);
        if (!stalled && !(scans++ & 1)) value = BIT(11);
    }
    if (addr >= (uintptr_t)D1_MIXER0_BASE + MIXER_UI_PALETTE &&
        addr < (uintptr_t)D1_MIXER0_BASE + MIXER_UI_PALETTE + 1024) {
        assert(!pwm && (reg[MIXER_UI_ATTR / 4] & MIXER_PALETTE_ACCESS));
        assert(value == colors++);
    }
    *r = value;
}

int main(void)
{
    u32 palette[256];
    for (unsigned i = 0; i < 256; ++i) palette[i] = i;
    pwm = BIT(5);
    stalled = true;
    assert(!ChargeFlip(0x43500000));
    assert(!reg[MIXER_UI_TOP_LADDR / 4]);
    stalled = false;
    assert(ChargeFlip(0x43500000));
    assert(reg[MIXER_UI_TOP_LADDR / 4] == 0x43500000);
    assert(ChargeHandoff(0x43a01000, palette));
    assert(pwm == BIT(5) && colors == 256 && scans == 8);
    assert(reg[MIXER_UI_TOP_LADDR / 4] == 0x43a01000);
    assert(reg[MIXER_UI_PITCH / 4] == RECOVERY_WIDTH);
    assert(reg[MIXER_UI_ATTR / 4] == (0xff000003u | MIXER_FBFMT_C8 << 8));
    return 0;
}
