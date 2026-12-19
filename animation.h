#ifndef SRGNBOOT_ANIMATION_H
#define SRGNBOOT_ANIMATION_H

#include <stdbool.h>
#include <stdint.h>

#define CHARGE_WIDTH 720
#define CHARGE_HEIGHT 1280

/* Paint the entire XRGB8888 panel. The stride is in bytes and must be a
 * multiple of four. A negative reading displays --%, never a guessed level. */
void DrawChargeFrame(uint32_t *pixels, unsigned pitch_bytes, uint64_t elapsed_ms,
                     int percent, bool charging);

#endif
