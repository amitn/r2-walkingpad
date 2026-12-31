// Battery voltage of the knob board.
#pragma once

#include <stdbool.h>

// Returns false if the ADC cannot be used; battery_read_mv() then always returns -1.
bool battery_init(void);

// The voltage in mV, or -1. With a USB cable in, this is the USB supply and not the battery.
int battery_read_mv(void);
