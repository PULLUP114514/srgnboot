/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "touch-io.h"
#include "recovery/platform.h"
#include <string.h>

#define PG_CFG1 0x02000124UL
#define PG_DATA 0x02000130UL
#define SCL 14
#define SDA 15

void delay_us(uint32_t us)
{
    udelay(us);
}

/* The shared SWIO driver services USB while waiting in the recovery bridge. */
void bridge_receive(void)
{
}

static void line(int pin, bool release)
{
    unsigned shift = (pin - 8) * 4;
    /* SWIO shares PG_DATA. A read/modify/write can latch high on an input
     * while the I²C pull-up is active; set zero before enabling its output. */
    if (!release)
        clrbits_le32(PG_DATA, BIT(pin));
    clrsetbits_le32(PG_CFG1, 15u << shift, (unsigned)!release << shift);
    udelay(3);
}

static bool clock_high(void)
{
    u32 value;
    line(SCL, true);
    return !readl_poll_timeout(PG_DATA, value, value & BIT(SCL), 2000);
}

static bool start(void)
{
    line(SDA, true);
    if (!clock_high() || !(readl(PG_DATA) & BIT(SDA)))
        return false;
    line(SDA, false);
    line(SCL, false);
    return true;
}

static bool bit(bool output, unsigned *input)
{
    line(SDA, output);
    if (!clock_high())
        return false;
    *input = !!(readl(PG_DATA) & BIT(SDA));
    line(SCL, false);
    return true;
}

static bool send_byte(unsigned data)
{
    unsigned sample;
    for (unsigned mask = 0x80; mask; mask >>= 1)
        if (!bit(data & mask, &sample))
            return false;
    return bit(true, &sample) && !sample;
}

static bool read_register(u8 reg, u8 *record, unsigned size)
{
    unsigned sample;
    bool ok = start() && send_byte(0x2a << 1) && send_byte(reg) &&
              start() && send_byte((0x2a << 1) | 1);
    for (unsigned i = 0; i < size && ok; ++i) {
        unsigned byte = 0;
        for (unsigned n = 0; n < 8 && ok; ++n) {
            ok = bit(true, &sample);
            if (ok)
                byte = (byte << 1) | sample;
        }
        record[i] = byte;
        if (ok)
            ok = bit(i == size - 1, &sample);
    }
    line(SCL, false);
    line(SDA, false);
    bool stopped = clock_high();
    line(SDA, true);
    return ok && stopped;
}

bool falcon_touch_read_record(u8 record[TOUCH_VERSION_SIZE])
{
    return read_register(0x90, record, TOUCH_VERSION_SIZE);
}

bool falcon_touch_read_signature(char text[TOUCH_SIGNATURE_HEX_SIZE])
{
    u8 signature[16];
    if (!read_register(0xa0, signature, sizeof(signature)))
        return false;

    u32 chip_id;
    memcpy(&chip_id, signature, sizeof(chip_id));
    if (!chip_id || chip_id == UINT32_MAX)
        return false;

    static const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < sizeof(signature); ++i) {
        /* Display each little-endian register as a hexadecimal word. */
        u8 byte = signature[i ^ 3];
        text[2 * i] = hex[byte >> 4];
        text[2 * i + 1] = hex[byte & 15];
    }
    text[2 * sizeof(signature)] = '\0';
    return true;
}

#ifdef SRGNBOOT_QC_DDR
bool falcon_touch_ram_ready(u8 frame[64])
{
    falcon_touch_bus_init();
    u64 start_ticks = counter_ticks();
    do {
        if (read_register(0, frame, 64) &&
            frame[0]=='T' && frame[1]=='K' && frame[2]==1 && frame[3]==64 &&
            (frame[5]&1) && frame[57]=='Q' && frame[58]=='C' && frame[59]=='R' &&
            frame[8]==frame[60] && frame[9]==frame[61] &&
            frame[10]==frame[62] && frame[11]==frame[63]) return true;
        udelay(10000);
    } while (counter_ticks()-start_ticks < 24u * 2000000u);
    return false;
}
#endif

void falcon_touch_bus_init(void)
{
    line(SDA, true);
    line(SCL, true);
}
