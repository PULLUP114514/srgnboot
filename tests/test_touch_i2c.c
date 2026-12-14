/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "recovery/platform.h"

static u32 sim_read(uintptr_t addr);
static void sim_modify(uintptr_t addr, u32 clear, u32 set);
static u64 ticks;
#define mmio_read32 sim_read
#define mmio_modify32 sim_modify
#define udelay(us) ((void)(ticks += (u64)(us) * 24))
#define counter_ticks() (ticks++)
#include "touch-io.c"

static const u8 reply[] = "TKV1\xf8\x27\x35\x01" "FR4";
static const u8 signature_reply[] = {
    0x20, 0x06, 0x62, 0x00, 0x67, 0x45, 0x23, 0x01,
    0xef, 0xcd, 0xab, 0x89, 0x76, 0x54, 0x32, 0x10
};
static const u8 unavailable_reply[sizeof(signature_reply)] = {
    0xff, 0xff, 0xff, 0xff
};
static const u8 *response = reply;
static unsigned response_size = TOUCH_VERSION_SIZE;
static u8 reg = 0x90;
static u32 cfg, latch;
static unsigned starts, stops, edge;
static bool slave_low, stuck_clock;

void falcon_payload_mark(const char *name)
{
    (void)name;
}

static bool released(unsigned pin)
{
    return !((cfg >> ((pin - 8) * 4)) & 15);
}

static u32 sim_read(uintptr_t addr)
{
    if (addr == PG_CFG1)
        return cfg;
    assert(addr == PG_DATA);
    return (released(SCL) && !stuck_clock ? BIT(SCL) : 0) |
           (released(SDA) && !slave_low ? BIT(SDA) : 0);
}

static void rising_edge(void)
{
    unsigned byte = edge / 9, bit_in_byte = edge % 9;
    ++edge;
    if (starts == 1 && byte < 2) {
        if (bit_in_byte == 8) {
            assert(released(SDA));
            slave_low = true;
        } else {
            const u8 command[] = {0x54, reg};
            assert(released(SDA) == !!(command[byte] & (0x80 >> bit_in_byte)));
        }
    } else if (starts == 2 && byte == 0) {
        if (bit_in_byte == 8) {
            assert(released(SDA));
            slave_low = true;
        } else {
            assert(released(SDA) == !!(0x55 & (0x80 >> bit_in_byte)));
        }
    } else if (starts == 2 && byte <= response_size) {
        if (bit_in_byte == 8)
            assert(released(SDA) == (byte == response_size));
        else {
            assert(released(SDA));
            slave_low = !(response[byte - 1] & (0x80 >> bit_in_byte));
        }
    }
}

static void sim_modify(uintptr_t addr, u32 clear, u32 set)
{
    u32 value = (sim_read(addr) & ~clear) | set;
    if (addr == PG_DATA) {
        latch = value;
        return;
    }
    assert(addr == PG_CFG1);
    bool prev_clock = released(SCL), prev_data = released(SDA);
    cfg = value;
    /* Model GPIO DAT readback as sampled pins even when the output latch held
     * a different value, including after a neighboring pin's SWIO writes. */
    if (!released(SCL)) assert(!(latch & BIT(SCL)));
    if (!released(SDA)) assert(!(latch & BIT(SDA)));
    if (!stuck_clock && prev_clock && released(SCL)) {
        if (prev_data && !released(SDA)) {
            if (starts)
                assert(edge == 19);
            ++starts;
            edge = 0;
        } else if (!prev_data && released(SDA) && starts) {
            assert(starts == 2 && edge == 9 * (1 + response_size) + 1);
            ++stops;
        }
    }
    if (!prev_clock && released(SCL) && starts && !stuck_clock)
        rising_edge();
    if (!released(SCL))
        slave_low = false;
}

int main(void)
{
    u8 data[TOUCH_VERSION_SIZE];
    latch = BIT(SCL) | BIT(SDA);
    falcon_touch_bus_init();
    assert(falcon_touch_read_record(data) && !memcmp(data, reply, sizeof(data)));
    assert(starts == 2 && stops == 1 && released(SDA) && released(SCL));
    latch = BIT(SCL) | BIT(SDA);
    starts = stops = edge = 0;
    assert(falcon_touch_read_record(data) && !memcmp(data, reply, sizeof(data)));
    assert(starts == 2 && stops == 1);
    char signature[TOUCH_SIGNATURE_HEX_SIZE];
    reg = 0xa0;
    response = signature_reply;
    response_size = sizeof(signature_reply);
    starts = stops = edge = 0;
    assert(falcon_touch_read_signature(signature));
    assert(!strcmp(signature, "006206200123456789abcdef10325476"));
    assert(starts == 2 && stops == 1);
    response = unavailable_reply;
    starts = stops = edge = 0;
    assert(!falcon_touch_read_signature(signature));
    assert(starts == 2 && stops == 1);
    u64 begin = ticks;
    stuck_clock = true;
    assert(!falcon_touch_read_signature(signature));
    assert(ticks - begin >= 2 * 2000 * 24 && ticks - begin < 2 * 2100 * 24);
    assert(released(SDA) && released(SCL));
    puts("Falcon CH32 I2C address, repeated START, ACK/NACK, clock timeout and open-drain latch passed");
}
