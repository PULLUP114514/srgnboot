/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "touch-meta.h"
#include <stdio.h>
#include "touch.h"
#include "touch-io.h"
#include "payload.h"
#include "ch32_flash.h"
#include "swio.h"

enum answer { NACK, MALFORMED, OLD, CURRENT, NEWER };
static enum answer replies[12];
static uint8_t flash[CH32_FLASH_SIZE];
static uint32_t target;
static unsigned attempts, resets, connects, reads, writes, ends, restarts, releases, elapsed, bus_init;
static bool present, read_ok, write_ok, connected, programming;
static const char *last_event, *last_detail;

static void reset_state(const uint8_t *image, size_t n)
{
    memset(replies, 0, sizeof(replies));
    memset(flash, 0xa5, sizeof(flash));
    memcpy(flash, image, n);
    attempts = resets = connects = reads = writes = ends = restarts = releases = elapsed = bus_init = 0;
    read_ok = write_ok = present = true;
    connected = programming = false;
    last_event = last_detail = NULL;
}

void delay_us(uint32_t us)
{
    elapsed += us;
}

void falcon_touch_bus_init(void)
{
    ++bus_init;
}

void falcon_touch_status(const char *message, const char *detail)
{
    last_event = message;
    last_detail = detail;
}

void falcon_payload_mark(const char *message)
{
    last_event = message;
}

bool falcon_touch_read_record(uint8_t record[TOUCH_VERSION_SIZE])
{
    assert(bus_init == 1 && !connected && attempts < sizeof(replies) / sizeof(*replies));
    enum answer reply = replies[attempts++];
    if (reply == NACK)
        return false;
    if (reply == MALFORMED) {
        memset(record, 0xff, TOUCH_VERSION_SIZE);
        return true;
    }
    uint32_t v = reply == OLD ? target - 1 : reply == CURRENT ? target : target + 1;
    memcpy(record, "TKV1", 4);
    memcpy(record + 4, &v, 4);
    memcpy(record + 8, "FR4", 4);
    return true;
}

void swio_reset_target(void)
{
    assert(!connected);
    ++resets;
}

bool ch32_link_connect(uint32_t *id)
{
    ++connects;
    *id = present ? 0x00620620 : 0;
    connected = present;
    return connected;
}

bool ch32_flash_begin(void)
{
    assert(connected && !programming);
    programming = true;
    return true;
}

static unsigned page_offset(uint32_t address)
{
    assert(connected && programming);
    unsigned offset = address - CH32_FLASH_BASE;
    assert(offset <= CH32_FLASH_SIZE - CH32_FLASH_PAGE_SIZE && !(offset % CH32_FLASH_PAGE_SIZE));
    return offset;
}

bool ch32_flash_read_page(uint32_t address, uint8_t *data)
{
    ++reads;
    memcpy(data, flash + page_offset(address), CH32_FLASH_PAGE_SIZE);
    return read_ok;
}

bool ch32_flash_page(uint32_t address, const uint8_t *data)
{
    ++writes;
    memcpy(flash + page_offset(address), data, CH32_FLASH_PAGE_SIZE);
    return write_ok;
}

bool ch32_flash_end(void)
{
    assert(connected && programming);
    programming = false;
    ++ends;
    return true;
}

bool ch32_link_restart(void)
{
    assert(connected && !programming);
    ++restarts;
    return true;
}

void swio_release(void)
{
    assert(connected);
    connected = false;
    ++releases;
}

static uint8_t *source;
int falcon_touch_fetch(uint8_t *image, unsigned size)
{
    assert(size == FR4_LENGTH);
    memcpy(image, source, size);
    return 0;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    FILE *file = fopen(argv[1], "rb");
    assert(file && !fseek(file, 0, SEEK_END));
    long size = ftell(file);
    assert(size > 0 && !fseek(file, 0, SEEK_SET));
    int len = size;
    uint8_t *image = source = malloc(size);
    uint8_t *fit = malloc(size);
    assert(len == (int)FR4_LENGTH && fread(image, 1, size, file) == (size_t)size && !fclose(file));
    target = FR4_VERSION;

    reset_state(image, len);
    image[16] ^= 1;
    assert(falcon_touch_check(fit) < 0 && bus_init && attempts == 6 && !connects && !writes);
    assert(!strcmp(last_event, "TOUCH IMAGE ERROR") && elapsed == 5100000);
    image[16] ^= 1;
    reset_state(image, len);
    replies[0] = CURRENT;
    assert(!falcon_touch_check(fit) && attempts == 1 && !resets && !connects && !elapsed);
    assert(!strcmp(last_event, "touch-current"));
    reset_state(image, len);
    replies[0] = NACK;
    replies[1] = MALFORMED;
    replies[2] = NEWER;
    assert(!falcon_touch_check(fit) && attempts == 3 && elapsed == 40000 && !resets && !connects);
    reset_state(image, len);
    replies[3] = CURRENT;
    assert(!falcon_touch_check(fit) && attempts == 4 && elapsed == 60000 && resets == 1 && !connects);

    reset_state(image, len);
    replies[0] = OLD;
    replies[1] = CURRENT;
    flash[0] ^= 1;
    flash[len - 1] ^= 1;
    assert(!falcon_touch_check(fit) && writes == 2 && reads == (unsigned)(len + 255) / 256);
    assert(!memcmp(flash, image, len));
    for (size_t i = len; i < sizeof(flash); ++i)
        assert(flash[i] == 0xa5);
    assert(ends == 1 && restarts == 1 && releases == 1 && elapsed == 20000);
    assert(!strcmp(last_event, "TOUCH UPDATED"));

    reset_state(image, len);
    present = false;
    assert(falcon_touch_check(fit) < 0 && attempts == 6 && resets == 1 && connects == 1);
    assert(!reads && !writes && elapsed == 10100000 && !strcmp(last_event, "NO TouchPad!"));
    assert(!strcmp(last_detail, "Please press key or touch to continue........"));
    reset_state(image, len);
    present = false;
    replies[0] = MALFORMED;
    assert(falcon_touch_check(fit) < 0 && !reads && !writes && elapsed == 5100000);
    assert(!strcmp(last_event, "TOUCH WRITE ERROR") && !last_detail);
    reset_state(image, len);
    assert(falcon_touch_check(fit) < 0 && !writes && ends == 1 && restarts == 1 && releases == 1);
    assert(attempts == 9 && elapsed == 5160000 && !strcmp(last_event, "TOUCH RESTART ERROR"));
    reset_state(image, len);
    replies[0] = OLD;
    read_ok = false;
    assert(falcon_touch_check(fit) < 0 && reads == 1 && !writes && releases == 1);
    reset_state(image, len);
    replies[0] = OLD;
    flash[0] ^= 1;
    write_ok = false;
    assert(falcon_touch_check(fit) < 0 && writes == 1 && attempts == 1 && releases == 1);
    free(source);
    free(fit);
    puts("Falcon touch integrity, cold readiness, repair boundaries, cleanup and timing passed");
}
