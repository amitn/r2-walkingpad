// Rotary encoder (PCNT quadrature on A=GPIO8, B=GPIO7) + push button (GPIO0).
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Initialize the encoder and the button. Call once at startup.
void knob_init(void);

// Consume the encoder movement since the last call, in detents
// (positive = clockwise). Returns 0 if the knob hasn't moved.
int knob_take_delta(void);

// Consume a button press. True once per press, as soon as the button goes down.
bool knob_take_pressed(void);

// How long the button has been down, 0 when it is up.
int knob_held_ms(void);

// --- debug input injection (the serial console emulates the knob) -------------
void knob_inject_delta(int detents);   // +CW / -CCW, as if rotated
void knob_inject_press(int ms);        // press and hold for this long

#ifdef __cplusplus
}
#endif
