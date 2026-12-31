#include "ui.h"

#include <stdio.h>
#include <string.h>

#include "font_digits.h"
#include "lvgl.h"

#define SPEED_MAX   120
#define HOLD_MS     800         // same as the knob, see app_main.c
#define BATTERY_LOW 15
#define PRESETS_MS  8000        // the preset page closes by itself

#define COL_LIME    0xB9F227    // the app icon's colours
#define COL_RED     0xE5383B
#define COL_AMBER   0xFFB020
#define COL_GREEN   0x1E8E5A
#define COL_TEXT    0xFFFFFF
#define COL_DIM     0x9AA5A0
#define COL_TRACK   0x22302B
#define COL_PANEL   0x1B2622

static const int PRESETS[] = { 20, 30, 40, 50, 60, 80, 100, 120 };
#define PRESET_COUNT ((int)(sizeof(PRESETS) / sizeof(PRESETS[0])))

static ui_event_cb_t s_cb;
static lv_font_t    *s_big;

static lv_obj_t *s_ring, *s_mark;                       // actual speed, and the target as a dot
static lv_obj_t *s_name, *s_battery;
static lv_obj_t *s_main;                                // everything below exists only when connected
static lv_obj_t *s_speed, *s_unit, *s_target, *s_target_lbl;
static lv_obj_t *s_stat_val[3];
static lv_obj_t *s_btn, *s_btn_lbl, *s_hold;
static lv_obj_t *s_wait, *s_spinner, *s_title, *s_note, *s_rows[UI_MAX_PADS], *s_row_lbl[UI_MAX_PADS];
static lv_obj_t *s_presets, *s_preset_btn[PRESET_COUNT];
static lv_timer_t *s_presets_timer;

static bool s_btn_is_stop;
static int  s_touch_hold;                               // hold progress of the on-screen button

static lv_color_t col(uint32_t rgb) { return lv_color_hex(rgb); }

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t rgb, int y)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, col(rgb), 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(l, "");
    lv_obj_align(l, LV_ALIGN_CENTER, 0, y);
    return l;
}

static lv_obj_t *layer(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, 360, 360);
    lv_obj_center(o);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_clickable(o, false);
    return o;
}

static lv_obj_t *button(lv_obj_t *parent, int w, int h, uint32_t rgb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, h / 2, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_bg_color(b, col(rgb), 0);
    return b;
}

static lv_obj_t *arc(lv_obj_t *parent)
{
    lv_obj_t *a = lv_arc_create(parent);
    lv_obj_set_size(a, 344, 344);
    lv_obj_center(a);
    lv_arc_set_rotation(a, 135);
    lv_arc_set_bg_angles(a, 0, 270);
    lv_arc_set_range(a, 0, SPEED_MAX);
    lv_arc_set_value(a, 0);
    lv_obj_set_clickable(a, false);
    lv_obj_set_style_arc_width(a, 12, LV_PART_MAIN);
    lv_obj_set_style_arc_width(a, 12, LV_PART_INDICATOR);
    return a;
}

static void set_hidden(lv_obj_t *o, bool hidden)
{
    if (hidden != lv_obj_is_hidden(o)) lv_obj_set_hidden(o, hidden);
}

// Setting a label redraws it even when the text is the same.
static void set_text(lv_obj_t *l, const char *text)
{
    if (strcmp(lv_label_get_text(l), text) != 0) lv_label_set_text(l, text);
}

// ---- events ----

// Stop acts as soon as the finger lands. Start has to be held, so a brush cannot start the belt,
// and a touch that began as Stop never turns into a Start.
static void btn_cb(lv_event_t *e)
{
    static uint32_t down;
    static bool     armed;
    switch (lv_event_get_code(e)) {
    case LV_EVENT_PRESSED:
        armed = !s_btn_is_stop;
        down = lv_tick_get();
        if (s_btn_is_stop) s_cb(UI_EV_STOP, 0);
        break;
    case LV_EVENT_PRESSING:
        if (!armed) break;
        if (s_btn_is_stop) { armed = false; s_touch_hold = 0; break; }
        s_touch_hold = (int)(lv_tick_elaps(down) * 100 / HOLD_MS);
        if (s_touch_hold >= 100) {
            armed = false;
            s_touch_hold = 0;
            s_cb(UI_EV_START, 0);
        }
        break;
    case LV_EVENT_RELEASED:
    case LV_EVENT_PRESS_LOST:
        armed = false;
        s_touch_hold = 0;
        break;
    default:
        break;
    }
}

static void name_cb(lv_event_t *e)     { (void)e; s_cb(UI_EV_LINK, 0); }
static void row_cb(lv_event_t *e)      { s_cb(UI_EV_PICK_PAD, (int)(intptr_t)lv_event_get_user_data(e)); }
static void open_cb(lv_event_t *e)     { (void)e; ui_show_presets(true); }
static void close_cb(lv_event_t *e)    { (void)e; ui_show_presets(false); }
static void timeout_cb(lv_timer_t *t)  { (void)t; ui_show_presets(false); }

static void preset_cb(lv_event_t *e)
{
    s_cb(UI_EV_SPEED, (int)(intptr_t)lv_event_get_user_data(e));
    ui_show_presets(false);
}

void ui_show_presets(bool show)
{
    set_hidden(s_presets, !show);
    if (show) {
        lv_timer_reset(s_presets_timer);
        lv_timer_resume(s_presets_timer);
    } else {
        lv_timer_pause(s_presets_timer);
    }
}

bool ui_presets_open(void) { return !lv_obj_is_hidden(s_presets); }

// ---- building ----

static void build_main(lv_obj_t *scr)
{
    s_main = layer(scr);

    s_speed = label(s_main, s_big ? s_big : &lv_font_montserrat_28, COL_TEXT, -62);
    s_unit = label(s_main, &lv_font_montserrat_18, COL_DIM, -8);
    lv_label_set_text(s_unit, "km/h");

    s_target = button(s_main, 150, 36, COL_PANEL);
    lv_obj_align(s_target, LV_ALIGN_CENTER, 0, 24);
    lv_obj_set_ext_click_area(s_target, 6);
    lv_obj_add_event_cb(s_target, open_cb, LV_EVENT_CLICKED, NULL);
    s_target_lbl = label(s_target, &lv_font_montserrat_18, COL_LIME, 0);

    static const char *const units[3] = { "time", "km", "steps" };
    for (int i = 0; i < 3; i++) {
        int x = (i - 1) * 84;
        s_stat_val[i] = label(s_main, &lv_font_montserrat_18, COL_TEXT, 0);
        lv_obj_align(s_stat_val[i], LV_ALIGN_CENTER, x, 62);
        lv_obj_t *u = label(s_main, &lv_font_montserrat_14, COL_DIM, 0);
        lv_label_set_text(u, units[i]);
        lv_obj_align(u, LV_ALIGN_CENTER, x, 81);
    }

    s_btn = button(s_main, 164, 58, COL_GREEN);
    lv_obj_align(s_btn, LV_ALIGN_CENTER, 0, 126);
    lv_obj_set_ext_click_area(s_btn, 10);
    lv_obj_set_style_clip_corner(s_btn, true, 0);
    lv_obj_set_style_pad_all(s_btn, 0, 0);
    lv_obj_add_event_cb(s_btn, btn_cb, LV_EVENT_ALL, NULL);
    s_hold = lv_obj_create(s_btn);
    lv_obj_remove_style_all(s_hold);
    lv_obj_set_size(s_hold, 0, 58);
    lv_obj_align(s_hold, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_bg_color(s_hold, col(COL_LIME), 0);
    lv_obj_set_style_bg_opa(s_hold, LV_OPA_50, 0);
    lv_obj_set_clickable(s_hold, false);
    s_btn_lbl = label(s_btn, &lv_font_montserrat_22, COL_TEXT, 0);
}

static void build_wait(lv_obj_t *scr)
{
    s_wait = layer(scr);
    lv_obj_set_clickable(s_wait, true);
    lv_obj_add_event_cb(s_wait, name_cb, LV_EVENT_CLICKED, NULL);
    s_spinner = lv_spinner_create(s_wait);
    lv_obj_set_size(s_spinner, 344, 344);
    lv_obj_center(s_spinner);
    lv_spinner_set_anim_params(s_spinner, 1600, 60);
    lv_obj_set_clickable(s_spinner, false);
    lv_obj_set_style_arc_width(s_spinner, 6, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_spinner, 6, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_spinner, col(COL_TRACK), LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_spinner, col(COL_LIME), LV_PART_INDICATOR);

    s_title = label(s_wait, &lv_font_montserrat_22, COL_TEXT, -78);
    s_note = label(s_wait, &lv_font_montserrat_18, COL_DIM, 0);
    lv_obj_set_width(s_note, 270);
    lv_label_set_long_mode(s_note, LV_LABEL_LONG_WRAP);
    for (int i = 0; i < UI_MAX_PADS; i++) {
        s_rows[i] = button(s_wait, 236, 44, COL_PANEL);
        lv_obj_align(s_rows[i], LV_ALIGN_CENTER, 0, -30 + i * 50);
        lv_obj_add_event_cb(s_rows[i], row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        s_row_lbl[i] = label(s_rows[i], &lv_font_montserrat_18, COL_TEXT, 0);
    }
}

static void build_presets(lv_obj_t *scr)
{
    s_presets = layer(scr);
    lv_obj_set_style_bg_color(s_presets, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_presets, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_presets, true);      // a tap beside the buttons closes it
    lv_obj_add_event_cb(s_presets, close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *t = label(s_presets, &lv_font_montserrat_18, COL_DIM, -140);
    lv_label_set_text(t, "km/h");

    static const int rows[] = { 2, 3, 3 };
    int n = 0;
    for (int r = 0; r < 3; r++) {
        for (int i = 0; i < rows[r]; i++, n++) {
            lv_obj_t *b = button(s_presets, 84, 72, COL_PANEL);
            lv_obj_set_style_radius(b, 24, 0);
            lv_obj_align(b, LV_ALIGN_CENTER, (2 * i - rows[r] + 1) * 47, -82 + r * 84);
            lv_obj_add_event_cb(b, preset_cb, LV_EVENT_CLICKED, (void *)(intptr_t)PRESETS[n]);
            lv_obj_t *l = label(b, &lv_font_montserrat_28, COL_TEXT, 0);
            lv_label_set_text_fmt(l, "%d", PRESETS[n] / 10);
            s_preset_btn[n] = b;
        }
    }
    s_presets_timer = lv_timer_create(timeout_cb, PRESETS_MS, NULL);
    ui_show_presets(false);
}

void ui_init(ui_event_cb_t cb)
{
    s_cb = cb;
    s_big = lv_tiny_ttf_create_data(font_digits_ttf, font_digits_ttf_len, 108);

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_scrollable(scr, false);

    s_ring = arc(scr);
    lv_obj_set_style_arc_color(s_ring, col(COL_TRACK), LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_ring, col(COL_LIME), LV_PART_INDICATOR);
    lv_obj_remove_style(s_ring, NULL, LV_PART_KNOB);

    s_mark = arc(scr);
    lv_obj_set_style_arc_opa(s_mark, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(s_mark, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_mark, col(COL_TEXT), LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_mark, 2, LV_PART_KNOB);

    build_main(scr);
    build_wait(scr);

    s_name = label(scr, &lv_font_montserrat_14, COL_DIM, -128);
    lv_obj_set_clickable(s_name, true);
    lv_obj_set_ext_click_area(s_name, 16);
    lv_obj_add_event_cb(s_name, name_cb, LV_EVENT_CLICKED, NULL);

    s_battery = label(scr, &lv_font_montserrat_14, COL_DIM, 0);

    build_presets(scr);
}

// ---- rendering ----

static void render_battery(const ui_model_t *m)
{
    static const char *const icons[] = { LV_SYMBOL_BATTERY_EMPTY, LV_SYMBOL_BATTERY_1, LV_SYMBOL_BATTERY_2,
                                         LV_SYMBOL_BATTERY_3, LV_SYMBOL_BATTERY_FULL };
    char t[16] = "";
    if (m->battery == UI_BATTERY_CABLE) snprintf(t, sizeof(t), LV_SYMBOL_CHARGE);
    else if (m->battery >= 0)           snprintf(t, sizeof(t), "%s %d%%", icons[(m->battery + 12) / 25], m->battery);
    set_text(s_battery, t);
    bool low = m->battery >= 0 && m->battery <= BATTERY_LOW;
    lv_obj_set_style_text_color(s_battery, col(low ? COL_RED : COL_DIM), 0);
    // In the gap of the speed ring. The other pages have a full ring, so there it sits inside it.
    lv_obj_align(s_battery, LV_ALIGN_CENTER, 0, m->screen == UI_CONNECTED ? 167 : 153);
}

static void render_main(const ui_model_t *m)
{
    char t[32];
    bool moving = m->belt == UI_BELT_MOVING || m->belt == UI_BELT_STOPPING;
    s_btn_is_stop = m->belt != UI_BELT_STOPPED;

    lv_arc_set_value(s_ring, m->speed);
    lv_arc_set_value(s_mark, m->target);
    lv_obj_set_style_arc_color(s_ring, col(m->belt == UI_BELT_STOPPING ? COL_AMBER : COL_LIME), LV_PART_INDICATOR);

    if (m->belt == UI_BELT_UNKNOWN) snprintf(t, sizeof(t), "-.-");
    else                            snprintf(t, sizeof(t), "%d.%d", m->speed / 10, m->speed % 10);
    set_text(s_speed, t);
    lv_obj_set_style_text_color(s_speed, col(moving ? COL_TEXT : COL_DIM), 0);

    set_text(s_unit, m->belt == UI_BELT_STARTING ? "starting" : m->belt == UI_BELT_STOPPING ? "stopping" : "km/h");
    lv_obj_set_style_text_color(s_unit,
        col(m->belt == UI_BELT_STARTING || m->belt == UI_BELT_STOPPING ? COL_AMBER : COL_DIM), 0);

    snprintf(t, sizeof(t), "%s %d.%d  " LV_SYMBOL_LIST, m->belt == UI_BELT_MOVING ? "Set" : "Start at",
             m->target / 10, m->target % 10);
    set_text(s_target_lbl, t);

    if (m->time_s >= 3600) snprintf(t, sizeof(t), "%d:%02d:%02d", m->time_s / 3600, m->time_s / 60 % 60, m->time_s % 60);
    else                   snprintf(t, sizeof(t), "%d:%02d", m->time_s / 60, m->time_s % 60);
    set_text(s_stat_val[0], t);
    snprintf(t, sizeof(t), "%d.%02d", m->distance_m / 1000, m->distance_m % 1000 / 10);
    set_text(s_stat_val[1], t);
    snprintf(t, sizeof(t), "%d", m->steps);
    set_text(s_stat_val[2], t);

    int hold = m->hold_pct > s_touch_hold ? m->hold_pct : s_touch_hold;
    if (s_btn_is_stop) hold = 0;
    if (hold > 100) hold = 100;
    lv_obj_set_width(s_hold, 164 * hold / 100);
    lv_obj_set_style_bg_color(s_btn, col(s_btn_is_stop ? COL_RED : COL_GREEN), 0);
    set_text(s_btn_lbl, s_btn_is_stop ? "STOP" : "Hold to start");
    lv_obj_set_style_text_font(s_btn_lbl, s_btn_is_stop ? &lv_font_montserrat_28 : &lv_font_montserrat_18, 0);

    for (int i = 0; i < PRESET_COUNT; i++) {
        lv_obj_set_style_bg_color(s_preset_btn[i], col(PRESETS[i] == m->target ? COL_GREEN : COL_PANEL), 0);
    }
}

static void render_wait(const ui_model_t *m)
{
    bool warn = m->lost_moving || m->stop_waiting;
    bool list = m->screen == UI_SEARCHING && m->pad_count > 0 && !warn;
    set_hidden(s_spinner, m->screen == UI_OFF);

    const char *title = m->lost_moving               ? "Connection lost"
                      : m->stop_waiting              ? "Not connected"
                      : m->screen == UI_CONNECTING   ? "Connecting"
                      : m->screen == UI_OFF          ? "Disconnected"
                      : list                         ? "Choose your pad"
                                                     : "Looking for\nyour WalkingPad";
    const char *note = m->stop_waiting               ? "Stop will be sent as soon as the pad is back.\n\nUse the pad's remote!"
                     : m->lost_moving                ? "The belt may still be moving.\n\nTap to stop it when the pad is back, or use its remote."
                     : m->screen == UI_OFF           ? "The phone app can connect now.\n\nPress the knob or tap here to connect again."
                     : m->screen == UI_CONNECTING    ? m->name
                                                     : "Is the pad switched on, and the phone app closed?";
    set_text(s_title, title);
    set_text(s_note, note);
    lv_obj_set_style_text_color(s_title, col(warn ? COL_RED : COL_TEXT), 0);
    lv_obj_set_style_text_color(s_note, col(warn ? COL_TEXT : COL_DIM), 0);
    lv_obj_align(s_title, LV_ALIGN_CENTER, 0, list ? -92 : -72);
    lv_obj_align(s_note, LV_ALIGN_CENTER, 0, 30);
    set_hidden(s_note, list);
    for (int i = 0; i < UI_MAX_PADS; i++) {
        bool on = list && i < m->pad_count;
        set_hidden(s_rows[i], !on);
        if (!on) continue;
        set_text(s_row_lbl[i], m->pads[i]);
        lv_obj_set_style_bg_color(s_rows[i], col(i == m->pad_sel ? COL_GREEN : COL_PANEL), 0);
    }
}

void ui_render(const ui_model_t *m)
{
    bool on = m->screen == UI_CONNECTED;
    set_hidden(s_ring, !on);
    set_hidden(s_mark, !on);
    set_hidden(s_main, !on);
    set_hidden(s_wait, on);
    if (!on) ui_show_presets(false);

    set_text(s_name, on ? m->name : m->screen == UI_OFF ? LV_SYMBOL_BLUETOOTH "  connect" : LV_SYMBOL_BLUETOOTH);
    lv_obj_set_style_text_color(s_name, col(on ? COL_DIM : COL_LIME), 0);

    render_battery(m);
    if (on) render_main(m);
    else    render_wait(m);
}
