/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <sys/mman.h>
#include <string.h>
#include "flash.h"
#include "nand.h"

static u8 storage[40 << 20], memory[8192];
static bool corrupt;
static unsigned erased, bad, unlocked, rootfs_good = 224;
static unsigned capacity = 128U << 20, erase_next;
static bool erase_test;
static u64 ticks;

#define R8(o) memory[o]
#define R16(o) (*(u16 *)(memory+(o)))
#define R32(o) (*(u32 *)(memory+(o)))
#define C32(o) R32(o)
#define udelay(n) ((void)0)
#define mdelay(n) ((void)0)
#define counter_ticks() (ticks += 24000)
#undef writel
#define writel(v,a) ((void)0)
#define dfu_run simulated_dfu_run
#include "../dfu.c"
#undef dfu_run
#include "../ota.c"

int dfu_run(unsigned mode)
{
    assert(erase_test && mode == MAILBOX->flags);
    return 0;
}

int nand_good(unsigned addr)
{
    if (erase_test) {
        assert(addr < capacity);
        return addr != bad;
    }
    assert(addr < NAND_DATA_BASE);
    return addr != bad && (addr < 0xb40000 || (addr - 0xb40000) / ERASE_BYTES < rootfs_good);
}
int nand_unlock(void) { ++unlocked; return 0; }
int falcon_nand_init(void) { return 0; }
unsigned nand_capacity(void) { return capacity; }
int nand_erase(unsigned addr)
{
    if (erase_test) {
        if (MAILBOX->flags == 1 && erase_next == bad)
            erase_next += ERASE_BYTES;
        assert(addr == erase_next && addr < capacity);
        erase_next += ERASE_BYTES;
        return 0;
    }
    assert(addr != bad && addr < 0x2740000);
    memset(storage+addr, 0xff, ERASE_BYTES);
    ++erased;
    return 0;
}
int nand_program(unsigned addr, const u8 *p)
{
    assert(addr % 2048 == 0 && addr < 0x2740000);
    memcpy(storage+addr, p, 2048);
    return 0;
}
int falcon_nand_read(unsigned base, unsigned span, unsigned pos, void *dst, unsigned n)
{
    assert(pos + n <= span);
    memcpy(dst, storage + base + pos, n);
    if (corrupt && n) *(u8 *)dst ^= 1;
    return 0;
}
void flash_screen(bool usb) { (void)usb; }
void flash_progress(const char *name, unsigned base, unsigned pos, unsigned got, unsigned written,
                    unsigned size, int result)
{
    (void)name; (void)base; (void)pos; (void)result;
    assert(written <= got && got <= size);
}
void maintenance_finish(unsigned f) { (void)f; }
int falcon_spi_init(void) { return 0; }

static unsigned step, fast_acks;
int spi_bytes(const u8 *out, u8 *in, unsigned bytes)
{
    const struct ota_frame *q = (const void *)out;
    struct ota_frame *r = (void *)in;
    if (bytes == OTA_FAST_HDR) {
        const u32 *request = (const void *)out;
        assert(request[0] == OTA_FAST_ACK && request[1] == 72 && request[2] == 2);
        assert(request[3] == 3 && request[4] == 0 && request[5] == crc32(0,out,20));
        ++fast_acks;
        memset(in, 0, bytes);
        return 0;
    }
    assert(bytes == sizeof(*q));
    assert(q->magic == OTA_MAGIC && q->crc == crc32(0,out,bytes-4));
    *r = (struct ota_frame){.magic=OTA_MAGIC, .session=71};
    switch (step++) {
    case 0:
        assert(q->arg == 1);
        r->session = 0; r->arg = 1;
        break;
    case 1:
        assert(q->arg == 2);
        r->op = 10; r->seq = 1; r->length = 40; r->data[0] = 3; r->data[4] = 1;
        sha256("abc", 3, r->data+8);
        break;
    case 2: case 3:
        assert(q->seq == step - 2);
        r->op = 11; r->seq = 2; r->length = 3; memcpy(r->data,"abc",3);
        break;
    case 4:
        assert(q->seq == 2 && q->offset == 3);
        r->op = 12; r->seq = 3; r->offset = 3;
        break;
    case 5:
        assert(q->seq == 3 && q->offset == 3 && q->arg == 3);
        r->session = 0;
        break;
    case 6: case 7:
        r->op = 13;
        break;
    default: assert(0);
    }
    r->crc = crc32(0,in,bytes-4);
    return 0;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    void *base = (void *)0x40000000UL;
    assert(mmap(base, 16 << 20, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED_NOREPLACE,
                -1, 0) == base);
    static u8 image[1 << 20];
    FILE *f = fopen(argv[1], "rb");
    assert(f);
    unsigned n = fread(image, 1, sizeof(image), f);
    fclose(f);
    assert(n && !flash_begin(3,n) && !flash_data(image,n) && !flash_end());
    assert(!memcmp(storage + 0x40000,image,n));
    unsigned before = erased;
    image[0] ^= 1;
    assert(!flash_begin(3,n) && !flash_data(image,n) && flash_end() == -EBADMSG && erased == before);
    assert(flash_begin(4,1) && flash_begin(2,1) && flash_begin(1,(10<<20)+1));
    /* The build uses a 199-LEB rootfs, even when just 149 PEBs are sent. */
    for (rootfs_good = 148; rootfs_good <= 205; ++rootfs_good) {
        unsigned calls = unlocked;
        int rc = flash_begin(2, 149 * ERASE_BYTES);
        assert(rc == (rootfs_good < 205 ? -ENOSPC : 0));
        assert(unlocked == calls + (rc == 0) && erased == before);
    }
    assert(flash_begin(2, 207 * ERASE_BYTES) == -ENOSPC && erased == before);
    rootfs_good = 224;
    bad = 0xb40000;
    assert(flash_begin(2,28<<20) == -ENOSPC && erased == before);
    assert(!flash_begin(2,ERASE_BYTES) && !flash_data(image,ERASE_BYTES) && !flash_end());
    assert(!memcmp(storage+bad+ERASE_BYTES,image,ERASE_BYTES));
    assert(erased-before == 223 && storage[0x273ffff] == 255 && storage[0x2740000] == 0);
    corrupt = true;
    assert(!flash_begin(1,17) && !flash_data(image,17) && flash_end() == -EIO && !flash_durable());
    corrupt = false;
    assert(falcon_ota_boot() == -ECANCELED && step == 8 && !memcmp(storage+0x140000,"abc",3));
    rx = (struct ota_frame){.op=10, .session=72, .seq=1, .length=40};
    rx.data[0] = 3;
    rx.data[4] = 3;
    sha256("abc", 3, rx.data+8);
    assert(!accept_begin());
    seq = 1;
    struct ota_frame batch = {.op=OTA_FAST_DATA,.session=72,.seq=2,.arg=2,.status=2,.length=3};
    memcpy(batch.data, "abc", 3);
    rx = batch;
    assert(!accept_fast_batch() && consumed == 3);
    rx = batch;
    assert(!accept_fast_batch() && consumed == 3 && fast_acks == 2);
    rx = (struct ota_frame){.op=12,.session=72,.seq=3,.offset=3};
    before = erased;
    assert(accept_end() == -EBADMSG && erased == before);
    rx = (struct ota_frame){.op=10, .session=73, .seq=1, .length=40};
    rx.data[0] = 3;
    rx.data[4] = 5;
    assert(!accept_begin() && !write_data((const u8 *)"abc",3));
    rx.length = 0;
    rx.offset = 3;
    assert(accept_end() == -EBADMSG && erased == before);
    struct mailbox *box = (void *)MAILBOX;
    box->sizes[1] = 65;
    bus_reset();
    setup((u8[]){1,11,1,0,0,0,0,0});
    setup((u8[]){0x21,1,0,0,0,0,65,0});
    assert(ep0_state == DATA_OUT);
    R8(0) = 42;
    R16(RXCOUNT) = 64; R16(CSR0) = 1; control_poll(true);
    R16(RXCOUNT) = 1; R16(CSR0) = 1; control_poll(true);
    assert(state == 5 && next == 1);
    setup((u8[]){0x21,1,1,0,0,0,0,0});
    assert(state == 6 && completed == 2 && storage[0x140040] == 42 && storage[0x140041] == 255);
    setup((u8[]){0xa1,3,0,0,0,0,6,0});
    assert(state == 2);
    setup((u8[]){0x21,0,0,0,0,0,0,0});
    assert(ep0_state == DETACH_IN);
    erase_test = true;
    memcpy(box->magic, "Mostima_", 8);
    memcpy(box->ui, "UI", 2);
    box->mode = 1;
    for (capacity = 128U << 20; capacity <= 512U << 20; capacity *= 2) {
        bad = capacity - 2 * ERASE_BYTES;
        box->flags = 1;
        erase_next = NAND_DATA_BASE;
        assert(!maintenance_run(true) && erase_next == capacity);
        box->flags = 2;
        erase_next = 0;
        assert(!maintenance_run(true) && erase_next == capacity);
    }
    puts("NAND, DFU, OTA and readback checks passed");
}
