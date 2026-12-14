/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdint.h>
extern uint32_t touch_actual;
int falcon_touch_check(uint8_t *image);
int falcon_touch_fetch(uint8_t *image, unsigned size);
