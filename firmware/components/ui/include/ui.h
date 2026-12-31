// The round screen. Plain LVGL with no ESP code, so it can also be rendered on a computer.
// Every function must be called with the LVGL lock held; events are delivered on the LVGL task.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define UI_MAX_PADS 4

#define UI_BATTERY_UNKNOWN  (-1)    // shows nothing
#define UI_BATTERY_CABLE    (-2)    // running from USB

typedef enum {
    UI_EV_STOP,         // the Stop button was touched
    UI_EV_START,        // the Start button was held
    UI_EV_SPEED,        // a preset was picked; arg is tenths of km/h
    UI_EV_PICK_PAD,     // a pad was picked from the list; arg is its index
    UI_EV_LINK,         // the name at the top, or the screen while not connected, was tapped
} ui_event_t;

typedef void (*ui_event_cb_t)(ui_event_t ev, int arg);

typedef enum {
    UI_SEARCHING,       // no pad connected; shows the pads found
    UI_CONNECTING,
    UI_OFF,             // disconnected on purpose
    UI_CONNECTED,
} ui_screen_t;

typedef enum { UI_BELT_UNKNOWN, UI_BELT_STOPPED, UI_BELT_STARTING, UI_BELT_MOVING, UI_BELT_STOPPING } ui_belt_t;

typedef struct {
    ui_screen_t screen;
    char        name[24];
    char        pads[UI_MAX_PADS][24];
    int         pad_count, pad_sel;
    ui_belt_t   belt;
    int         speed, target;          // tenths of km/h
    int         time_s, distance_m, steps;
    bool        lost_moving;            // the link dropped while the belt was moving
    bool        stop_waiting;           // a Stop will be sent when the link returns
    int         battery;                // percent, or one of UI_BATTERY_*
    int         hold_pct;               // how far the knob has been held towards Start, 0..100
} ui_model_t;

void ui_init(ui_event_cb_t cb);
void ui_render(const ui_model_t *m);
void ui_show_presets(bool show);
bool ui_presets_open(void);
