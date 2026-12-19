#include "animation.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Nontrivial stride checks that the renderer leaves row padding alone. */
static uint32_t frame[CHARGE_HEIGHT][CHARGE_WIDTH + 4];
static uint32_t saved[CHARGE_HEIGHT][CHARGE_WIDTH + 4];

static void Render(uint64_t ms, int percent, bool charging)
{
    DrawChargeFrame(frame[0], sizeof(frame[0]), ms, percent, charging);
    for (int y = 0; y < CHARGE_HEIGHT; ++y) {
        assert(frame[y][0] == 0);
        for (int x = CHARGE_WIDTH; x < CHARGE_WIDTH + 4; ++x)
            assert(frame[y][x] == 0xa5a5a5a5);
    }
}

int main(void)
{
    memset(frame, 0xa5, sizeof(frame));
    Render(0, 68, true);
    /* Scale the 76 px port by 1.8 about its original top-left corner. */
    assert(!frame[0][27] && frame[0][28] == 0x81989f);
    assert(frame[0][164] && !frame[0][165]);
    assert(frame[45][96] == 0x74deeb);   /* Bolt */
    assert(frame[102][64] == 0x74deeb && frame[102][128] == 0x74deeb);
    assert(frame[110][96] != 0);         /* First launch, already visible */
    assert(frame[430][360] == 0xa7bcc2); /* Outer ring */
    assert(frame[455][360] == 0x74deeb); /* First tick lit */
    assert(frame[640][175] == 0x24383e); /* Tick 75 unlit */
    assert(frame[585][285] == 0xe5eff2); /* Readout */

    /* Three distinct launches by 900 ms, then a fixed first contact near
     * (282,445). The highlight has vanished 180 ms later. */
    Render(900, 68, true);
    assert(frame[243][178] && frame[150][195] && frame[141][92]);
    Render(1480, 68, true);
    assert(frame[445][282] > 0xa7bcc2 && frame[434][277]);
    Render(1660, 68, true);
    assert(frame[445][282] == 0xa7bcc2 && !frame[434][277]);

    Render(2356, 100, true);
    assert(frame[640][175] == 0x74deeb);
    memcpy(saved, frame, sizeof(frame));
    Render(8356, 100, true);
    assert(memcmp(saved, frame, sizeof(frame)) == 0);

    Render(0, -1, false);
    assert(!frame[110][96] && frame[455][360] == 0x24383e);
    assert(frame[640][285] == 0xe5eff2 && frame[640][360] == 0xe5eff2);
    memcpy(saved, frame, sizeof(frame));
    Render(UINT64_MAX, -1, false);
    assert(memcmp(saved, frame, sizeof(frame)) == 0);

    for (int i = 0; i <= 100; ++i)
        Render(UINT64_MAX - (uint64_t)i * 59, i, true);
    puts("charge animation tests passed");
    return 0;
}
