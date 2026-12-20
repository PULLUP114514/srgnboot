// SPDX-License-Identifier: GPL-2.0-or-later
#include <assert.h>
#include <setjmp.h>
#include <string.h>
#define SRGNBOOT_C8 1
#include "recovery/platform.h"

static u64 ms;
static uintptr_t front, drawn;

/* Only hart 0's machine context, LCD priority and its pending word are
 * accessible. Other requests must survive even in the same pending word. */
static struct {
    u32 enable[6], priority, threshold;
} plic, original;
static u32 pending;
static unsigned claims, completions, writes;
enum Reply { Normal, Delayed, Reassert, Stuck, NoClaim, Unexpected };
static enum Reply reply;

static u32 *PlicRegister(uintptr_t addr)
{
    if (addr == 0x100001a8) return &plic.priority;
    if (addr == 0x10200000) return &plic.threshold;
    assert(addr >= 0x10002000 && addr < 0x10002018 && !(addr & 3));
    return &plic.enable[(addr - 0x10002000) / 4];
}

static u32 ReadPlic(uintptr_t addr)
{
    if (addr == 0x1000100c) return pending;
    assert(!front);
    if (addr != 0x10200004) return *PlicRegister(addr);
    for (unsigned i = 0; i < 6; ++i)
        assert(plic.enable[i] == (i == 3 ? BIT(10) : 0));
    assert(plic.priority > plic.threshold && (pending & BIT(10)));
    ++claims;
    if (reply == Unexpected) return 107;
    if (reply == NoClaim || (reply == Delayed && claims <= 2)) return 0;
    pending &= ~BIT(10);
    return 106;
}

static void WritePlic(u32 value, uintptr_t addr)
{
    assert(!front);
    ++writes;
    if (addr != 0x10200004) {
        *PlicRegister(addr) = value;
        return;
    }
    assert(value == 106 && !(pending & BIT(10)) && plic.enable[3] == BIT(10));
    ++completions;
    if (reply == Stuck || (reply == Reassert && completions == 1))
        pending |= BIT(10);
}

static void SetupPlic(enum Reply mode, bool lcd)
{
    for (unsigned i = 0; i < 6; ++i)
        plic.enable[i] = 0x80000801u + i;
    plic.threshold = 7;
    plic.priority = 0;
    original = plic;
    pending = BIT(11) | (lcd ? BIT(10) : 0);
    claims = completions = writes = 0;
    reply = mode;
}

#undef readl
#undef writel
#define readl ReadPlic
#define writel WritePlic
#define counter_ticks() (ms * 24000)
#define udelay(us) (ms += (us) / 1000)
#include "../charge.c"

enum Scenario {
    Timeout, Renew, Hold, FullBattery, Unplug, Glitch, Unknown, NoPanel, Miss,
    BouncedHold, TwoPresses, HoldWithoutPanel, LateHold, PressOnWake, Idle, EpochUnavailable
};
static enum Scenario scenario;
static jmp_buf cut;
static unsigned draws, starts, stops, flips, samples, publishes;
static u64 first;

void ChargeInitPins(void) {}
bool ChargeKeyDown(void)
{
    if (scenario == Renew)
        return ms < 31000 && (ms % 7500) >= 7000;
    if (scenario == PressOnWake)
        return true;
    if (scenario == LateHold)
        return ms >= 9900;
    if (scenario == EpochUnavailable)
        return ms >= 10200;
    if (scenario == BouncedHold)
        return ms >= 500 && (ms < 1200 || ms >= 1210);
    if (scenario == TwoPresses)
        return (ms >= 500 && ms < 1500) || (ms >= 1600 && ms < 2500);
    return (scenario == Hold || scenario == HoldWithoutPanel) && ms >= 500;
}

bool ChargeSample(unsigned *flags, unsigned *percent)
{
    ++samples;
    if (scenario == Unknown || (scenario == Glitch && ms >= 2000 && ms < 2500))
        return false;
    *flags = Valid | Charging | External;
    if ((scenario == Unplug && ms >= 1000) || (scenario == Glitch && ms < 4000))
        *flags = Valid;
    if (scenario == FullBattery) *flags = Valid | Full;
    if (scenario == Idle) *flags = Valid | External;
    *percent = 72;
    return true;
}

void DrawChargeFrame(u32 *pixels, unsigned pitch, u64 age, int percent, bool animate)
{
    (void)age;
    assert((uintptr_t)pixels != front && pitch == 2880);
    assert(percent == (scenario == Unknown || (scenario == Glitch && ms >= 2100 && ms < 2600)
                       ? -1 : 72));
    if (scenario == FullBattery || scenario == Unknown || scenario == Idle)
        assert(!animate);
    if (!draws++) first = ms;
    drawn = (uintptr_t)pixels;
}

void cache_publish(void) { ++publishes; }
bool ChargeStart(uintptr_t fb)
{
    assert(fb == drawn && draws == publishes && !front);
    ++starts;
    if (scenario == NoPanel || scenario == HoldWithoutPanel) return false;
    front = fb;
    return true;
}

bool ChargeFlip(uintptr_t fb)
{
    assert(front && fb != front);
    assert(fb == drawn && draws == publishes);
    if (++flips == 1 && scenario == Miss) return false;
    front = fb;
    return true;
}

void epass_panel_stop(void)
{
    assert(front && !stops);
    front = 0;
    ++stops;
}
void ChargeDone(void)
{
    if (scenario != EpochUnavailable) longjmp(cut, 1);
}

static void CheckPanel(enum Scenario mode, u64 expected, bool boot, bool lcd)
{
    scenario = mode;
    SetupPlic(Normal, lcd);
    ms = 100;
    draws = starts = stops = flips = samples = publishes = front = drawn = 0;
    if (setjmp(cut)) {
        assert(!boot && stops == (mode != NoPanel));
    } else {
        bool live = false;
        assert(RunChargeMode(&live));
        assert(boot && live == !!front && live == (!lcd && mode != HoldWithoutPanel));
        assert(stops == (lcd && mode != HoldWithoutPanel));
    }
    assert(!memcmp(&plic, &original, sizeof(plic)));
    assert(boot && lcd ? (completions == 1 && pending == BIT(11)) : !writes);
    assert(ms >= expected && ms < expected + 50);
    assert(samples && starts && (mode == NoPanel || mode == HoldWithoutPanel || starts == 1));
    if (mode == Unknown) assert(first == 2350);
    if (mode == FullBattery || mode == Idle || mode == Unknown) assert(draws == 1);
    if (mode == Renew) assert(samples > 120 && flips > 800);
}

static void Check(enum Scenario mode, u64 expected, bool boot)
{
    CheckPanel(mode, expected, boot, true);
    if (boot && (mode == Hold || mode == HoldWithoutPanel))
        CheckPanel(mode, expected, boot, false);
}

static void CheckDrain(enum Reply mode, bool lcd, bool success, unsigned reads, unsigned acks)
{
    SetupPlic(mode, lcd);
    assert(DrainChargeTcon() == success);
    assert(claims == reads && completions == acks);
    assert((writes != 0) == lcd);
    assert(pending == (BIT(11) | (success ? 0 : BIT(10))));
    assert(!memcmp(&plic, &original, sizeof(plic)));
}

int main(void)
{
    CheckDrain(Normal, false, true, 0, 0);
    CheckDrain(Delayed, true, true, 3, 1);
    CheckDrain(Reassert, true, true, 2, 2);
    CheckDrain(Stuck, true, false, 16, 16);
    CheckDrain(NoClaim, true, false, 16, 0);
    CheckDrain(Unexpected, true, false, 1, 0);
    Check(Timeout, 10100, false);
    Check(FullBattery, 10100, false);
    Check(Idle, 10100, false);
    Check(Renew, 40000, false);
    Check(Hold, 2000, true);
    Check(LateHold, 11400, true);
    Check(PressOnWake, 1600, true);
    Check(Unplug, 3600, false);
    Check(Glitch, 10100, false);
    Check(Unknown, 12350, false);
    Check(NoPanel, 4100, false);
    Check(Miss, 10100, false);
    Check(BouncedHold, 2000, true);
    Check(TwoPresses, 12520, false);
    Check(HoldWithoutPanel, 2000, true);
    Check(EpochUnavailable, 11700, true);
    return 0;
}
