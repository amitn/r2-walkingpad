// Battery level from its voltage. Plain C, tested on the computer.
#pragma once

#include <stdbool.h>

typedef struct {
    bool cable;         // running from USB; the battery itself cannot be measured then
    int  percent;       // in steps of 5, or -1 while it is not known
    int  mv16;          // smoothed voltage, times 16
} battery_level_t;

void battery_level_init(battery_level_t *b);

// Call once a second with the voltage in mV. Returns true if `cable` or `percent` changed.
bool battery_level_update(battery_level_t *b, int mv);
