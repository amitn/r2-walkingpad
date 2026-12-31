// Deep sleep of the ESP32-S3. A touch, the ring or the button wakes it, which is a full restart.
// The second ESP32 on the board is not affected: no line from here leads to its power or reset.
#pragma once

// Call first in app_main(): gives the pins back that were held during the sleep. Returns what ended
// the sleep, or NULL after a normal start.
const char *power_start(void);

// Turns off the panel, the haptics and the chip. Bluetooth must be stopped before. With wake_after_s
// above 0 it also wakes by itself after that time. Returns only if no pin could wake it again.
void power_deep_sleep(int wake_after_s);

// The serial console asks for a sleep of at most this long, to test it with the cable in.
void power_request_test(int seconds);
int  power_take_test(void);     // the seconds asked for, once, or 0
