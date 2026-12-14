/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <string.h>
#include "touch-meta.h"
#include <stdbool.h>
#include <stddef.h>
#include "touch.h"
#include "touch-io.h"
#include "sha256.h"
#include "payload.h"
#include "ch32_platform.h"
#include "swio.h"
#include "ch32_flash.h"

#define VERSION_RETRY_US 20000

static uint32_t version(const uint8_t *record)
{
    uint32_t value;
    if (memcmp(record, "TKV1", 4) || memcmp(record + 8, "FR4", 4))
        return 0;
    memcpy(&value, record + 4, sizeof(value));
    return value == UINT32_MAX ? 0 : value;
}

static uint32_t installed_version(bool *responded)
{
    uint8_t record[TOUCH_VERSION_SIZE];
    for (unsigned i = 0; i < 3; ++i) {
        if (i)
            delay_us(VERSION_RETRY_US);
        if (falcon_touch_read_record(record)) {
            *responded = true;
            uint32_t v = version(record);
            if (v)
                return v;
        }
    }
    return 0;
}

static bool program(const uint8_t *image, unsigned size)
{
    bool ok = ch32_flash_begin();
    for (unsigned i = 0; i < size && ok; i += CH32_FLASH_PAGE_SIZE) {
        uint8_t page[CH32_FLASH_PAGE_SIZE];
        unsigned n = size - i < sizeof(page) ? size - i : sizeof(page);
        ok = ch32_flash_read_page(CH32_FLASH_BASE + i, page);
        if (ok && memcmp(page, image + i, n)) {
            /* Keep the suffix outside the image on the final erase page. */
            memcpy(page, image + i, n);
            ok = ch32_flash_page(CH32_FLASH_BASE + i, page);
        }
    }
    bool closed = ch32_flash_end();
    bool restarted = ch32_link_restart();
    swio_release();
    return ok && closed && restarted;
}

uint32_t touch_actual;

int falcon_touch_check(uint8_t *image)
{
    /* BMC packaging checks the embedded touch digest before flashing. */
    static const uint8_t expected[32] __attribute__((section(".rodata.touch_digest"))) = FR4_HASH;
    const char *error = "TOUCH IMAGE ERROR";
    uint8_t actual[32];
    falcon_touch_bus_init();
    bool responded = false;
    uint32_t current = installed_version(&responded);
    if (!current) {
        /* A wedged I²C transaction or a late-starting application may recover
         * after reset without entering flash programming mode. */
        swio_reset_target();
        delay_us(VERSION_RETRY_US);
        current = installed_version(&responded);
    }
    touch_actual = current;
    if (current >= FR4_VERSION) {
        falcon_payload_mark("touch-current");
        return 0;
    }
    if (falcon_touch_fetch(image, FR4_LENGTH))
        goto fail;
    sha256(image, FR4_LENGTH, actual);
    if (memcmp(actual, expected, sizeof(actual)))
        goto fail;
    error = "TOUCH WRITE ERROR";
    uint32_t id = 0;
    if (!ch32_link_connect(&id)) {
        if (responded || id)
            goto fail;
        falcon_touch_status("NO TouchPad!", "Please press key or touch to continue........");
        delay_us(10000000);
        return -1;
    }
    falcon_touch_status("TOUCH UPDATE", NULL);
    if (!program(image, FR4_LENGTH))
        goto fail;
    delay_us(VERSION_RETRY_US);
    error = "TOUCH RESTART ERROR";
    touch_actual = installed_version(&responded);
    if (touch_actual != FR4_VERSION)
        goto fail;
    falcon_touch_status("TOUCH UPDATED", NULL);
    return 0;
fail:
    falcon_touch_status(error, NULL);
    delay_us(5000000);
    return -1;
}
