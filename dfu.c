/* SPDX-License-Identifier: GPL-2.0-or-later */
/* D1s polled EP0 sequencing shared with uopbridge. */
#include <errno.h>
#include <string.h>
#include "flash.h"
#include "maintenance.h"
#include "nand.h"

#define USB_BASE 0x04100000UL
#define CCU_BASE 0x02001000UL
#ifndef R8
static inline uintptr_t mmio(uintptr_t address)
{
    /* The FIFO contents must reach the controller before TXPKTRDY does. */
    __asm__ volatile ("fence iorw, iorw" ::: "memory");
    return address;
}
#define R8(o) (*(volatile uint8_t *)mmio(USB_BASE + (o)))
#define R16(o) (*(volatile uint16_t *)mmio(USB_BASE + (o)))
#define R32(o) (*(volatile uint32_t *)mmio(USB_BASE + (o)))
#define C32(o) (*(volatile uint32_t *)mmio(CCU_BASE + (o)))
#endif

#define POWER 0x40
#define INDEX 0x42
#define INTRTX 0x44
#define INTRRX 0x46
#define INTRTXE 0x48
#define INTRRXE 0x4a
#define INTRUSB 0x4c
#define INTRUSBE 0x50
#define CSR0 0x82
#define RXCOUNT 0x88
#define FADDR 0x98

#define EP0_RX_READY 0x01
#define EP0_TX_READY 0x02
#define EP0_SENT_STALL 0x04
#define EP0_DATA_END 0x08
#define EP0_SETUP_END 0x10
#define EP0_SEND_STALL 0x20
#define EP0_ACK_RX 0x40
#define EP0_ACK_SETUP 0x80

static const u8 device[] = {18,1,0,2,0,0,0,64,0x3a,0x1f,0x10,0x10,0,1,1,2,3,1};
static const u8 qualifier[] = {10,6,0,2,0,0,0,64,1,0};
static u8 config[] = {
    9,2,45,0,1,1,0,0x80,100,
    9,4,0,0,0,0xfe,1,2,4,
    9,4,0,1,0,0xfe,1,2,5,
    9,4,0,2,0,0xfe,1,2,6,
    9,0x21,0x0f,0xe8,3,0,16,0x10,1
};
static char serial[36] = "EP-";
static const char *const labels[] = {"","ePass","srgnboot DFU",serial,"opensbi","boot","rootfs"};
static const unsigned ids[] = {3,1,2};
static u8 reply[80], packet[4096];
static u8 configuration, pending_address, alt, state, completed;
static unsigned next, requested, count, uploaded, flags;
static const u8 *control_data;
static unsigned control_left;
static bool control_zlp;
static enum { IDLE, DATA_IN, DATA_OUT, STATUS_IN, ADDRESS_IN, DETACH_IN } ep0_state;

static uint16_t le16(const uint8_t *p)
{
    return p[0] | ((uint16_t)p[1] << 8);
}

static void fifo_read(unsigned ep, uint8_t *p, unsigned n)
{
    while (n--)
        *p++ = R8(ep * 4);
}

static void fifo_write(unsigned ep, const uint8_t *p, unsigned n)
{
    while (n--)
        R8(ep * 4) = *p++;
}


static void reset_transfer(void)
{
    state = 2;
    next = uploaded = 0;
}

static void bus_reset(void)
{
    configuration = pending_address = alt = 0;
    ep0_state = IDLE;
    R8(INDEX) = R8(FADDR) = 0;
    reset_transfer();
}

static void stall(void)
{
    R16(CSR0) = EP0_ACK_RX | EP0_SEND_STALL;
    ep0_state = IDLE;
}

static void status(void)
{
    R16(CSR0) = EP0_ACK_RX | EP0_DATA_END;
    ep0_state = STATUS_IN;
}

static void control_send_next(void)
{
    unsigned n = control_left > 64 ? 64 : control_left;
    fifo_write(0, control_data, n);
    control_data += n;
    control_left -= n;
    bool last = control_left == 0 && (!control_zlp || n == 0);
    R16(CSR0) = EP0_TX_READY | (last ? EP0_DATA_END : 0);
    ep0_state = last ? IDLE : DATA_IN;
}

static void control_send(const uint8_t *data, unsigned n, unsigned requested)
{
    control_data = data;
    control_left = n < requested ? n : requested;
    control_zlp = n < requested && (control_left & 63) == 0;
    R16(CSR0) = EP0_ACK_RX;
    control_send_next();
}


static void descriptor(unsigned value, unsigned len)
{
    unsigned type = value >> 8, index = value & 255;
    if (type == 1)
        control_send(device, sizeof(device), len);
    else if (type == 2 || (type == 7 && !(flags & 4))) {
        config[1] = type;
        control_send(config, sizeof(config), len);
    } else if (type == 6 && !(flags & 4))
        control_send(qualifier, sizeof(qualifier), len);
    else if (type == 0x21)
        control_send(config + 36, 9, len);
    else if (type == 3 && index < 7) {
        reply[0] = 4;
        reply[1] = 3;
        reply[2] = 9;
        reply[3] = 4;
        if (index) {
            reply[0] = 2;
            for (const char *p = labels[index]; *p; ++p) {
                reply[reply[0]++] = *p;
                reply[reply[0]++] = 0;
            }
        }
        control_send(reply, reply[0], len);
    } else
        stall();
}

static void setup(const u8 *s)
{
    unsigned req = s[0] * 256 + s[1], value = le16(s+2), len = le16(s+6);
    unsigned id = ids[alt];
    memset(reply, 0, sizeof(reply));
    switch (req) {
    case 0x8006: case 0x8106: descriptor(value, len); return;
    case 0x8000: case 0x8100: case 0x8200: control_send(reply, 2, len); return;
    case 5: pending_address = value; status(); ep0_state = ADDRESS_IN; return;
    case 9: configuration = value; alt = 0; reset_transfer(); status(); return;
    case 0x8008: reply[0] = configuration; control_send(reply, 1, len); return;
    case 0x810a: reply[0] = alt; control_send(reply, 1, len); return;
    case 0x010b:
        if (value >= 3) break;
        alt = value;
        reset_transfer();
        status();
        return;
    case 0x2104: case 0x2106:
        reset_transfer();
        status();
        return;
    case 0xa105:
        reply[0] = state;
        control_send(reply, 1, len);
        return;
    case 0xa103:
        if (state == 6) state = 2;
        reply[0] = state == 10 ? 3 : 0;
        reply[4] = state;
        control_send(reply, 6, len);
        return;
    case 0x2101:
        if (len > sizeof(packet) || (state != 2 && state != 5) || value != next ||
            !MAILBOX->sizes[alt] || (completed & BIT(alt))) break;
        if (!len) {
            if (state != 5 || flash_end()) state = 10;
            else {
                completed |= BIT(alt);
                state = 6;
                next = 0;
            }
            status();
            return;
        }
        if (!next && flash_begin(id, MAILBOX->sizes[alt])) {
            state = 10;
            break;
        }
        count = 0;
        requested = len;
        ep0_state = DATA_OUT;
        R16(CSR0) = EP0_ACK_RX;
        return;
    case 0xa102: {
        if (!len || len > sizeof(packet) || (state != 2 && state != 9) || value != next)
            break;
        unsigned n = min(len, parts[id].size - uploaded);
        if (falcon_nand_read(parts[id].base, parts[id].size, uploaded, packet, n)) {
            state = 10;
            break;
        }
        uploaded += n;
        ++next;
        state = 9;
        if (n < len) reset_transfer();
        control_send(packet, n, len);
        return;
    }
    case 0x2100:
        if (state != 2 || !completed) break;
        for (unsigned i = 0; i < 3; ++i)
            if (MAILBOX->sizes[i] && !(completed & BIT(i))) return stall();
        status();
        ep0_state = DETACH_IN;
        return;
    }
    stall();
}

static void control_poll(bool interrupted)
{
    R8(INDEX) = 0;
    uint16_t csr = R16(CSR0);
    if (csr & EP0_SENT_STALL) {
        R16(CSR0) = 0;
        ep0_state = IDLE;
    }
    if (csr & EP0_SETUP_END) {
        R16(CSR0) = EP0_ACK_SETUP;
        ep0_state = IDLE;
        csr = R16(CSR0);
    }
    if (ep0_state == DETACH_IN && interrupted && !(csr & (EP0_TX_READY | EP0_DATA_END))) {
        R8(POWER) = 0;
        mdelay(100);
        maintenance_finish(flags);
        return;
    }
    if ((ep0_state == ADDRESS_IN || ep0_state == STATUS_IN) &&
        interrupted && !(csr & (EP0_TX_READY | EP0_DATA_END))) {
        if (ep0_state == ADDRESS_IN) R8(FADDR) = pending_address;
        ep0_state = IDLE;
    }
    if (csr & EP0_RX_READY) {
        unsigned n = R16(RXCOUNT);
        if (ep0_state == DATA_OUT && n && n <= requested - count) {
            fifo_read(0, packet + count, n);
            count += n;
            if (count == requested) {
                state = flash_data(packet, count) ? 10 : 5;
                ++next;
                status();
            } else if (n == 64) {
                R16(CSR0) = EP0_ACK_RX;
            } else {
                state = 10;
                stall();
            }
        } else if (ep0_state == IDLE && n == 8) {
            uint8_t s[8];
            fifo_read(0, s, 8);
            setup(s);
        } else if (ep0_state == IDLE && n == 0) {
            R16(CSR0) = EP0_ACK_RX;
        } else {
            stall();
        }
    } else if (ep0_state == DATA_IN && interrupted && !(csr & EP0_TX_READY)) {
        control_send_next();
    }
}


int dfu_run(unsigned mode)
{
    flags = mode;
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t word = *(volatile uint32_t *)(uintptr_t)(0x03006200u + 4 * i);
        for (unsigned j = 0; j < 8; ++j)
            serial[3 + 8 * i + j] = "0123456789abcdef"[(word >> (28 - 4 * j)) & 15u];
    }
    C32(0xa8c) |= 1u << 8;
    C32(0xa8c) &= ~(1u << 24);
    C32(0xa70) &= ~(1u << 30);
    udelay(10);
    C32(0xa70) |= 1u << 30;
    C32(0xa8c) |= 1u << 24;
    udelay(10);
    R8(POWER) = 0;
    /* FEL leaves its pull-up active; the host must see a disconnect first. */
    udelay(250000);
    R32(0x1810) &= ~(1u << 3);
    R32(0x410) = (R32(0x410) & ~(1u << 3)) | (1u << 5);
    R32(0x420) |= 1;
    uint32_t iscr = R32(0x400);
    iscr &= ~((0x3fu << 10) | (7u << 4));
    iscr |= (3u << 12) | (3u << 14) | (1u << 16) | (1u << 17);
    R32(0x400) = iscr;
    R8(0x41) = 0;
    R8(0x7c) = 0;
    /* Interrupt status is polled; CPU interrupts remain disabled. */
    R16(INTRTXE) = 1;
    R16(INTRRXE) = 0;
    R8(INTRUSBE) = 0x24;
    R16(INTRTX) = 0xffff;
    R16(INTRRX) = 0xffff;
    R8(INTRUSB) = 0xff;
    bus_reset();
    udelay(1000);
    R8(POWER) = mode & 4 ? 0x40 : 0x60;
    for (;;) {
        u8 events = R8(INTRUSB);
        R8(INTRUSB) = events;
        uint16_t tx_events = R16(INTRTX);
        R16(INTRTX) = tx_events;
        if (events & 0x24)
            bus_reset();
        else
            control_poll(tx_events & 1);
    }
}
