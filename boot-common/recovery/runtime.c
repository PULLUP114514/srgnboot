/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "platform.h"

#define CCU 0x02001000UL

void *memcpy(void *dest, const void *src, size_t length)
{
    u8 *out = dest;
    const u8 *in = src;
    for (size_t i = 0; i < length; ++i)
        out[i] = in[i];
    return dest;
}

void *memset(void *dest, int value, size_t length)
{
    u8 *out = dest;
#ifdef SRGNBOOT_PACKED
    /* Clear aligned XRGB scanlines in words, not 3.5 MiB of byte stores. */
    typedef u64 Word __attribute__((may_alias));
    if (!value && !((uintptr_t)out & 7)) {
        while (length >= sizeof(Word)) {
            *(Word *)out = 0;
            out += sizeof(Word);
            length -= sizeof(Word);
        }
    }
#endif
    for (size_t i = 0; i < length; ++i)
        out[i] = value;
    return dest;
}

bool epass_enable_periph_pll(void)
{
    const uintptr_t pll = CCU + 0x20;
    u32 status = readl(pll);
    if ((status & (BIT(31) | BIT(28))) == (BIT(31) | BIT(28)))
        return true;

    writel(BIT(31) | BIT(30) | BIT(29) | BIT(27) | (49 << 8), pll);
    return !readl_poll_timeout(pll, status, status & BIT(28), 10000);
}
