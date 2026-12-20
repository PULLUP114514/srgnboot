// SPDX-License-Identifier: GPL-2.0-or-later
#include "recovery/platform.h"
#include "maintenance.h"
#include "boot_logo.h"
#include "animation.h"

/* After the 1 MiB .late region, below the reserved Linux C8 buffer. */
#define FRAME_A 0x43100000UL
#define FRAME_B 0x43500000UL
#define FRAME_BYTES (CHARGE_WIDTH * CHARGE_HEIGHT * 4u)
_Static_assert(FRAME_A + FRAME_BYTES <= FRAME_B && FRAME_B + FRAME_BYTES <= LOGO_PALETTE_ADDR,
               "charge frame overlap");
_Static_assert(CHARGE_WIDTH == PANEL_WIDTH && CHARGE_HEIGHT == PANEL_HEIGHT, "panel size");

enum {
    Valid = BIT(1), Charging = BIT(2), Full = BIT(3), External = BIT(4),
    HoldMs = 1500, VisibleMs = 10000, UnplugMs = 2500, SampleMs = 250, FrameMs = 33
};

static u64 NowMs(void)
{
    return counter_ticks() / 24000;
}

/* D1s LCD0 is PLIC source 106. An earlier scan can leave a request latched
 * even after panel shutdown has cleared GINT0. The hart's IRQs stay masked. */
enum { Lcd = 106, Bank = Lcd / 32, Plic = 0x10000000, LcdPending = Plic + 0x1000 + 4 * Bank };

static bool DrainChargeTcon(void)
{
    enum { LastSource = 175, Words = LastSource / 32 + 1 };
    const u32 bit = BIT(Lcd % 32);
    const uintptr_t priority = Plic + 4 * Lcd;
    const uintptr_t mie = Plic + 0x2000;
    const uintptr_t threshold = Plic + 0x200000, claim = threshold + 4;
    u32 saved[Words];

    if (!(readl(LcdPending) & bit))
        return true;

    /* Claim is destructive. Isolate LCD0 in hart 0's M-mode context first. */
    u32 oldPriority = readl(priority), oldThreshold = readl(threshold);
    for (unsigned i = 0; i < Words; ++i) {
        saved[i] = readl(mie + 4 * i);
        writel(0, mie + 4 * i);
    }
    writel(1, priority);
    writel(0, threshold);
    writel(bit, mie + 4 * Bank);

    /* Allow arbitration and re-sampling after completion, but never spin
     * forever on an asserted line. Complete while the source is enabled. */
    bool unexpected = false;
    for (unsigned i = 0; i < 16; ++i) {
        udelay(1);
        if (!(readl(LcdPending) & bit))
            break;
        u32 irq = readl(claim);
        if (irq == Lcd)
            writel(irq, claim);
        else if (irq) {
            unexpected = true;
            break;
        }
    }
    writel(0, mie + 4 * Bank);
    writel(oldThreshold, threshold);
    writel(oldPriority, priority);
    for (unsigned i = 0; i < Words; ++i)
        writel(saved[i], mie + 4 * i);
    return !unexpected && !(readl(LcdPending) & bit);
}

/* Only a confirmed long press returns. False means the IRQ did not drain. */
bool RunChargeMode(bool *live)
{
    ChargeInitPins();
    u64 start = NowMs(), deadline = start + 4000;
    u64 changed = start, pressedAt = start, unplug = 0, sample = 0, frame = 0, origin = 0;
    bool raw = false, held = false, lit = false, animate = false, dirty = true;
    bool stopping = false;
    int percent = -1;
    uintptr_t back = FRAME_A;
    for (;;) {
        u64 now = NowMs();
        bool down = ChargeKeyDown();
        if (down != raw) {
            raw = down;
            changed = now;
        }
        if (now - changed >= 20 && held != raw) {
            held = raw;
            if (held)
                pressedAt = changed;
            else if (lit)
                deadline = now + VisibleMs;
        }
        if (held && raw && now - pressedAt >= HoldMs) {
            /* Polling TRI_FINISH with IRQ delivery masked normally leaves the
             * link ready for C8 handoff. Stop it before claiming a stale LCD0. */
            *live = lit && !(readl(LcdPending) & BIT(Lcd % 32));
            if (*live)
                return true;
            if (lit)
                epass_panel_stop();
            return DrainChargeTcon();
        }

        if (!stopping && now >= sample) {
            sample = now + SampleMs;
            unsigned flags, soc;
            bool valid = ChargeSample(&flags, &soc) && (flags & Valid) && soc <= 100;
            bool charging = valid && (flags & Charging) && !(flags & Full);
            int value = valid ? (int)soc : -1;
            if (!valid || (flags & (Charging | Full | External)))
                unplug = 0;
            else if (!unplug)
                unplug = now;
            if (charging && !animate)
                origin = now;
            dirty |= value != percent || animate != charging;
            percent = value;
            animate = charging;
        }
        if (!stopping && !held && !raw &&
            (now >= deadline || (unplug && now - unplug >= UnplugMs))) {
            if (lit)
                epass_panel_stop();
            lit = false;
            stopping = true;
            sample = now;
        }
        if (stopping) {
            /* Keep PG7 live until GET supplies the epoch for CHARGE_DONE.
             * No more CHRG polls: the C3 timeout covers an unreachable BMC. */
            if (!raw && !held && now >= sample) {
                ChargeDone();
                sample = now + SampleMs;
            }
            udelay(2000);
            continue;
        }
        /* Wait briefly for a fresh gauge reading. Missing data is not unplug. */
        if (now >= frame && (dirty || animate) &&
            (lit || percent >= 0 || now - start >= 2250 || (held && now - pressedAt >= 1000))) {
            frame = now + FrameMs;
            DrawChargeFrame((u32 *)back, CHARGE_WIDTH * 4, now - origin, percent, animate);
            cache_publish();
            if (!lit) {
                if (!ChargeStart(back)) {
                    frame = NowMs() + 200;
                    continue;
                }
                lit = true;
                origin = NowMs();
                deadline = origin + VisibleMs;
            } else if (!ChargeFlip(back)) {
                /* Do not recycle the front buffer on a missed vblank. */
                continue;
            }
            back = back == FRAME_A ? FRAME_B : FRAME_A;
            dirty = false;
        }
        udelay(2000);
    }
}
