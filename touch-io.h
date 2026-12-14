/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define TOUCH_VERSION_SIZE 12
#define TOUCH_SIGNATURE_HEX_SIZE 33

void falcon_touch_bus_init(void);
bool falcon_touch_read_record(uint8_t record[TOUCH_VERSION_SIZE]);
bool falcon_touch_read_signature(char text[TOUCH_SIGNATURE_HEX_SIZE]);
#ifdef SRGNBOOT_QC_DDR
bool falcon_touch_ram_ready(uint8_t frame[64]);
#endif
void falcon_touch_status(const char *message, const char *detail);
