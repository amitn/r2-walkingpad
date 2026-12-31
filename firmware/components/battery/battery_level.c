#include "battery_level.h"

#include <stdlib.h>

// With a cable in, the board puts the USB supply on the pin: about 4.6 V. A lithium cell ends at 4.2 V.
#define CABLE_MV    4350
#define STEP        5
#define MOVE        4       // the level has to be this far from the shown step before the step changes

// Voltage of the cell while the knob runs on it. Under load a full one settles near 4.03 V.
// Measured on this board by github.com/TimeLincoln/desk-knob (MIT).
static const struct { int mv, percent; } CURVE[] = {
    { 3000, 0 },  { 3300, 5 },  { 3500, 10 }, { 3600, 20 }, { 3650, 30 },
    { 3700, 40 }, { 3750, 50 }, { 3800, 62 }, { 3900, 79 }, { 4030, 100 },
};
#define POINTS ((int)(sizeof(CURVE) / sizeof(CURVE[0])))

static int level_of(int mv)
{
    if (mv <= CURVE[0].mv) return 0;
    for (int i = 1; i < POINTS; i++) {
        if (mv >= CURVE[i].mv) continue;
        return CURVE[i - 1].percent + (mv - CURVE[i - 1].mv) * (CURVE[i].percent - CURVE[i - 1].percent) /
                                      (CURVE[i].mv - CURVE[i - 1].mv);
    }
    return 100;
}

void battery_level_init(battery_level_t *b)
{
    *b = (battery_level_t){ .percent = -1 };
}

bool battery_level_update(battery_level_t *b, int mv)
{
    if (mv <= 0) return false;
    battery_level_t old = *b;

    b->cable = mv > CABLE_MV;
    if (b->cable) {
        b->percent = -1;
        return old.cable != b->cable || old.percent != b->percent;
    }
    if (old.percent < 0) b->mv16 = mv * 16;         // just started or unplugged
    else                 b->mv16 += mv - b->mv16 / 16;

    int level = level_of(b->mv16 / 16);
    if (old.percent < 0 || abs(level - old.percent) >= MOVE) b->percent = (level + STEP / 2) / STEP * STEP;
    return old.cable != b->cable || old.percent != b->percent;
}
