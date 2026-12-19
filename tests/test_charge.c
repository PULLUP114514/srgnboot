// SPDX-License-Identifier: GPL-2.0-or-later
#include <assert.h>
#include <setjmp.h>
#include <string.h>
#define SRGNBOOT_C8 1
#include "recovery/platform.h"

static u64 ms;
static uintptr_t front, drawn;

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

static void Check(enum Scenario mode, u64 expected, bool boot)
{
    scenario = mode;
    ms = 100;
    draws = starts = stops = flips = samples = publishes = front = drawn = 0;
    if (setjmp(cut)) {
        assert(!boot && stops == (mode != NoPanel));
    } else {
        bool live = RunChargeMode();
        assert(boot && live == (front != 0));
        if (mode == EpochUnavailable)
            assert(!live && stops == 1);
        else
            assert(live == (mode != HoldWithoutPanel) && !stops);
    }
    assert(ms >= expected && ms < expected + 50);
    assert(samples && starts && (mode == NoPanel || mode == HoldWithoutPanel || starts == 1));
    if (mode == Unknown) assert(first == 2350);
    if (mode == FullBattery || mode == Idle || mode == Unknown) assert(draws == 1);
    if (mode == Renew) assert(samples > 120 && flips > 800);
}

int main(void)
{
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
