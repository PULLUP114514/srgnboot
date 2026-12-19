// Emit ten seconds of XRGB8888 from the same renderer used by srgnboot.
#include "animation.h"
#include <stdio.h>

int main(void)
{
    static uint32_t frame[CHARGE_HEIGHT][CHARGE_WIDTH];
    for (unsigned i = 0; i < 300; ++i) {
        DrawChargeFrame(frame[0], sizeof(frame[0]), i * 1000 / 30, 68, true);
        if (fwrite(frame, sizeof(frame), 1, stdout) != 1)
            return 1;
    }
    return fflush(stdout) != 0;
}
