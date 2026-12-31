// WalkingPad knob. Turn = speed, press = stop, hold = start.
//
// One task (app_task) owns the control logic and does everything in a fixed order each round:
// input, control, Bluetooth writes, then the screen. Nothing before the screen step can block, so a
// Stop goes out within one round. The Bluetooth stack and LVGL run in their own tasks and only put
// messages on the queue.
#include <string.h>

#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "battery.h"
#include "battery_level.h"
#include "display.h"
#include "fbdump.h"
#include "haptics.h"
#include "knob.h"
#include "pad_ble.h"
#include "pad_ctl.h"
#include "power.h"
#include "ui.h"

static const char *TAG = "app";

#define TICK_MS         10
#define HOLD_MS         800             // same as the on-screen button, see ui.c
#define SCREEN_MS       50
#define SLEEP_MS        (5 * 60 * 1000) // idle time until the screen goes dark and the pad is released
#define SLEEP_LOST_MS   (30 * 60 * 1000) // the same if the link dropped while the belt was moving
#define DEEP_SLEEP_MS   1000            // from dark to deep sleep, so that the link can close
#define WAKE_MS         500             // after deep sleep: input this early is what woke it
#define TARGET_SAVE_MS  3000
#define BATTERY_MS      1000
#define RESCAN_MS       2000
#define NO_NAME         "WalkingPad"    // shown until the pad has told its name
#define NAME_WAIT_MS    3000            // the name comes in a separate advert, usually right after
#define DEFAULT_TARGET  20

typedef struct {
    enum { MSG_BLE, MSG_UI } kind;
    union {
        pad_ble_msg_t ble;
        struct { ui_event_t ev; int arg; } ui;
    };
} msg_t;

typedef struct { pad_addr_t addr; char name[PAD_NAME_LEN]; } found_t;

static QueueHandle_t s_q;
static nvs_handle_t  s_nvs;

// Everything below belongs to app_task.
static pad_ctl_t   s_ctl;
static ui_screen_t s_screen = UI_SEARCHING;
static bool        s_have_saved;
static pad_addr_t  s_saved, s_current;
static char        s_name[PAD_NAME_LEN], s_saved_name[PAD_NAME_LEN];
static found_t     s_found[UI_MAX_PADS];
static int         s_found_n, s_found_sel;
static int64_t     s_rescan_at, s_search_at;
static int         s_saved_target;
static int64_t     s_target_changed_at;
static battery_level_t s_battery;
static int64_t     s_active_at;             // last input, or the belt moving
static int64_t     s_dark_at;               // when the screen went dark
static const char *s_woke_by;               // what ended the deep sleep, NULL after a normal start

static int64_t now_ms(void) { return esp_timer_get_time() / 1000 + 1; }     // never 0

// ---- messages from other tasks ----

static void on_ble(const pad_ble_msg_t *m)
{
    msg_t msg = { .kind = MSG_BLE, .ble = *m };
    // Losing an advert or a reading is harmless, losing a link change is not.
    bool may_drop = m->ev == PAD_BLE_FOUND || m->ev == PAD_BLE_RX;
    xQueueSend(s_q, &msg, may_drop ? 0 : portMAX_DELAY);
}

static void on_ui(ui_event_t ev, int arg)
{
    msg_t msg = { .kind = MSG_UI, .ui = { ev, arg } };
    if (ev == UI_EV_STOP) xQueueSendToFront(s_q, &msg, pdMS_TO_TICKS(100));
    else                  xQueueSend(s_q, &msg, 0);
}

// ---- saved settings ----

static void load_settings(void)
{
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        e = nvs_flash_init();
    }
    ESP_ERROR_CHECK(e);
    ESP_ERROR_CHECK(nvs_open("walkingpad", NVS_READWRITE, &s_nvs));

    int32_t target = DEFAULT_TARGET;
    nvs_get_i32(s_nvs, "target", &target);
    pad_ctl_init(&s_ctl, target);
    s_saved_target = s_ctl.target;

    size_t n = sizeof(s_saved);
    s_have_saved = nvs_get_blob(s_nvs, "pad", &s_saved, &n) == ESP_OK && n == sizeof(s_saved);
    n = sizeof(s_saved_name);
    if (nvs_get_str(s_nvs, "pad_name", s_saved_name, &n) != ESP_OK || strcmp(s_saved_name, NO_NAME) == 0) {
        s_saved_name[0] = 0;
    }
}

static void save_pad(void)
{
    if (s_have_saved && memcmp(&s_saved, &s_current, sizeof(s_saved)) == 0 && strcmp(s_saved_name, s_name) == 0) return;
    s_saved = s_current;
    s_have_saved = true;
    strlcpy(s_saved_name, s_name, sizeof(s_saved_name));
    nvs_set_blob(s_nvs, "pad", &s_saved, sizeof(s_saved));
    nvs_set_str(s_nvs, "pad_name", s_saved_name);
    nvs_commit(s_nvs);
}

// Waits until the knob has been still for a while, to spare the flash.
static void save_target(int64_t now)
{
    static int last;
    if (s_ctl.target != last) { last = s_ctl.target; s_target_changed_at = now; }
    if (s_ctl.target == s_saved_target || now - s_target_changed_at < TARGET_SAVE_MS) return;
    s_saved_target = s_ctl.target;
    nvs_set_i32(s_nvs, "target", s_saved_target);
    nvs_commit(s_nvs);
}

// ---- connection ----

static void search(void)
{
    s_screen = UI_SEARCHING;
    s_found_n = 0;
    s_found_sel = 0;
    s_rescan_at = 1;        // at once
    s_search_at = now_ms();
}

static void connect_to(const pad_addr_t *addr, const char *name)
{
    s_current = *addr;
    strlcpy(s_name, name[0] ? name : NO_NAME, sizeof(s_name));
    ESP_LOGI(TAG, "connecting to %s", s_name);
    if (pad_ble_connect(addr)) s_screen = UI_CONNECTING;
    else                       search();
}

// Lets go of the pad so the phone app can use it. The belt keeps doing what it does, so this is only
// offered while it stands still.
static void release(void)
{
    s_screen = UI_OFF;
    pad_ble_scan_stop();
    pad_ble_disconnect();
}

static void on_found(const pad_ble_msg_t *m)
{
    if (s_screen != UI_SEARCHING) return;
    if (s_have_saved && memcmp(&m->addr, &s_saved, sizeof(s_saved)) == 0) {
        const char *name = m->name[0] ? m->name : s_saved_name;
        if (name[0] || now_ms() - s_search_at >= NAME_WAIT_MS) connect_to(&m->addr, name);
        return;
    }
    int i = 0;
    while (i < s_found_n && memcmp(&s_found[i].addr, &m->addr, sizeof(m->addr)) != 0) i++;
    if (i == UI_MAX_PADS) return;
    if (i == s_found_n) {
        s_found_n++;
        strcpy(s_found[i].name, NO_NAME);
    }
    s_found[i].addr = m->addr;
    if (m->name[0]) strlcpy(s_found[i].name, m->name, sizeof(s_found[i].name));
}

static void on_ble_msg(const pad_ble_msg_t *m, int64_t now)
{
    switch (m->ev) {
    case PAD_BLE_READY:
        s_rescan_at = 1;
        s_search_at = now;
        break;
    case PAD_BLE_FOUND:
        on_found(m);
        break;
    case PAD_BLE_UP:
        if (s_screen == UI_OFF) { pad_ble_disconnect(); break; }
        save_pad();
        s_screen = UI_CONNECTED;
        s_active_at = now;
        s_rescan_at = 0;
        pad_ctl_link_up(&s_ctl, now);
        break;
    case PAD_BLE_DOWN:
        pad_ctl_link_down(&s_ctl, now);
        if (s_screen != UI_OFF) search();
        break;
    case PAD_BLE_RX: {
        int r = pad_ctl_rx(&s_ctl, m->data, m->len, now);
        static int belt = -1, speed = -1;
        if ((r & PAD_RX_STATUS) && (s_ctl.st.belt != belt || s_ctl.st.speed != speed)) {
            static const char *const names[] = { "standby", "idle", "starting", "running" };
            belt = s_ctl.st.belt;
            speed = s_ctl.st.speed;
            ESP_LOGI(TAG, "pad %s %d.%d target %d.%d", names[belt], speed / 10, speed % 10, s_ctl.target / 10, s_ctl.target % 10);
        }
        if (r & PAD_RX_ODD) ESP_LOG_BUFFER_HEX_LEVEL(TAG, m->data, m->len, ESP_LOG_INFO);
        break;
    }
    }
}

static void keep_connected(int64_t now)
{
    if (s_screen == UI_SEARCHING && s_rescan_at && now >= s_rescan_at) {
        s_rescan_at = pad_ble_scan() ? 0 : now + RESCAN_MS;
    }
    if (pad_ctl_silent(&s_ctl, now)) {
        ESP_LOGW(TAG, "the pad went silent, reconnecting");
        pad_ctl_link_down(&s_ctl, now);
        s_screen = UI_CONNECTING;       // until the link is reported closed
        pad_ble_disconnect();
    }
}

// ---- input ----

static void stop(int64_t now)
{
    ESP_LOGI(TAG, "stop");
    pad_ctl_stop(&s_ctl, now);
}

static void start(int64_t now)
{
    bool ok = pad_ctl_start(&s_ctl, now);
    ESP_LOGI(TAG, "start at %d.%d: %s", s_ctl.target / 10, s_ctl.target % 10, ok ? "ok" : "refused");
}

static void on_ui_event(ui_event_t ev, int arg, int64_t now)
{
    switch (ev) {
    case UI_EV_STOP:
        stop(now);
        break;
    case UI_EV_START:
        start(now);
        break;
    case UI_EV_SPEED:
        pad_ctl_set_target(&s_ctl, arg, now);
        break;
    case UI_EV_PICK_PAD:
        if (s_screen == UI_SEARCHING && arg < s_found_n) connect_to(&s_found[arg].addr, s_found[arg].name);
        break;
    case UI_EV_LINK:
        if (s_screen == UI_OFF) search();
        else if (s_ctl.lost_moving) stop(now);
        else if (s_screen == UI_CONNECTED && s_ctl.have_status && !pad_ctl_active(&s_ctl)) release();
        break;
    }
}

// The knob picks from the list only before the first pad is saved. After that a press always means
// Stop, and another pad can still be picked by touch.
static bool choosing_pad(void)
{
    return s_screen == UI_SEARCHING && s_found_n > 0 && !s_have_saved;
}

// Returns how far the knob has been held towards Start, in percent.
static int on_knob(int delta, bool pressed, int64_t now)
{
    static bool may_start;      // this press began with the belt standing still

    if (pressed) {
        may_start = false;
        if (s_screen == UI_OFF)        search();
        else if (choosing_pad())       connect_to(&s_found[s_found_sel].addr, s_found[s_found_sel].name);
        else if (pad_ctl_can_start(&s_ctl, now) && !pad_ctl_active(&s_ctl)) may_start = true;
        else                           stop(now);       // also while the link is down or the state unknown
    }
    if (delta) {
        if (choosing_pad()) s_found_sel = ((s_found_sel + delta) % s_found_n + s_found_n) % s_found_n;
        else if (s_screen == UI_CONNECTED) pad_ctl_set_target(&s_ctl, s_ctl.target + delta, now);
    }

    int held = knob_held_ms();
    if (!held || !may_start) return 0;
    if (held < HOLD_MS) return held * 100 / HOLD_MS;
    may_start = false;
    start(now);
    return 0;
}

// ---- output ----

static void write_to_pad(int64_t now)
{
    static const char *const names[] = { "", "status", "manual mode", "start belt", "stop", "pause", "speed" };
    uint8_t f[PAD_FRAME_LEN];
    pad_tx_t tx = pad_ctl_next(&s_ctl, now, f);
    if (tx == PAD_TX_NONE) return;
    if (tx != PAD_TX_POLL) ESP_LOGI(TAG, "TX %s %02x %02x", names[tx], f[2], f[3]);
    if (!pad_ble_write(f, sizeof(f))) pad_ctl_tx_failed(&s_ctl, now);
}

static void read_battery(int64_t now)
{
    static int64_t read_at;
    if (now < read_at) return;
    read_at = now + BATTERY_MS;
    int mv = battery_read_mv();
    if (!battery_level_update(&s_battery, mv)) return;
    if (s_battery.cable) ESP_LOGI(TAG, "on USB power (%d mV)", mv);
    else                 ESP_LOGI(TAG, "battery %d%% (%d mV)", s_battery.percent, mv);
}

static void draw(int hold_pct, int64_t now)
{
    static ui_model_t m;
    memset(&m, 0, sizeof(m));
    m.screen = s_screen;
    strlcpy(m.name, s_name, sizeof(m.name));
    m.pad_count = s_found_n;
    m.pad_sel = choosing_pad() ? s_found_sel : -1;
    for (int i = 0; i < s_found_n; i++) strlcpy(m.pads[i], s_found[i].name, sizeof(m.pads[i]));

    const pad_status_t *st = &s_ctl.st;
    m.belt = !s_ctl.have_status              ? UI_BELT_UNKNOWN
           : pad_ctl_stopping(&s_ctl)        ? UI_BELT_STOPPING
           : pad_ctl_starting(&s_ctl)        ? UI_BELT_STARTING
           : st->belt == PAD_BELT_RUNNING    ? UI_BELT_MOVING
                                             : UI_BELT_STOPPED;
    m.target = s_ctl.target;
    if (s_ctl.have_status) {
        m.speed = st->speed;
        m.time_s = st->time_s;
        m.distance_m = st->distance_m;
        m.steps = st->steps;
    }
    m.lost_moving = s_ctl.lost_moving;
    m.stop_waiting = pad_ctl_stop_waiting(&s_ctl, now);
    m.battery = s_battery.cable ? UI_BATTERY_CABLE : s_battery.percent >= 0 ? s_battery.percent : UI_BATTERY_UNKNOWN;
    m.hold_pct = hold_pct;

    // If LVGL is busy drawing, skip this one; the next is 50 ms away.
    if (!lvgl_port_lock(5)) return;
    ui_render(&m);
    lvgl_port_unlock();
}

// ---- sleep ----

static void go_dark(int64_t now)
{
    release();
    display_sleep();
    s_dark_at = now;
}

// The input that ends the deep sleep does nothing else, like the one that lights a dark screen. The
// button may still be down when the restart is over.
static bool waking(int64_t now)
{
    static bool done;
    static int64_t began;
    if (!s_woke_by || done) return false;
    if (!began) began = now;
    done = now - began >= WAKE_MS && knob_held_ms() == 0;
    return !done;
}

// Only on the battery: with a cable in there is nothing to save, and the USB port would vanish.
static void deep_sleep_if_due(int64_t now)
{
    static int test_s;
    int asked = power_take_test();
    if (asked && !pad_ctl_active(&s_ctl) && !s_ctl.lost_moving) {
        test_s = asked;
        if (!display_is_asleep()) go_dark(now);
    }
    if (!display_is_asleep()) { test_s = 0; return; }
    if (now - s_dark_at < DEEP_SLEEP_MS || (!test_s && s_battery.percent < 0)) return;
    pad_ble_stop();
    power_deep_sleep(test_s);
    ESP_LOGE(TAG, "nothing could wake it, restarting instead");
    esp_restart();
}

// ---- main loop ----

static void app_task(void *arg)
{
    int64_t draw_at = 0;
    s_active_at = now_ms();
    if (s_woke_by) ESP_LOGI(TAG, "woken by %s", s_woke_by);
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));

    for (;;) {
        esp_task_wdt_reset();
        static msg_t msg;
        bool got = xQueueReceive(s_q, &msg, pdMS_TO_TICKS(TICK_MS)) == pdTRUE;
        int64_t now = now_ms();

        int  delta = knob_take_delta();
        bool pressed = knob_take_pressed();
        if (waking(now)) {
            delta = 0;
            pressed = false;
            if (got && msg.kind == MSG_UI) got = false;
        }
        bool input = delta != 0 || pressed || (got && msg.kind == MSG_UI) || knob_held_ms() > 0;
        bool asleep = display_is_asleep();
        if (asleep && input) {
            // The input that wakes the screen does nothing else. The pad was released on going to
            // sleep, so there is nothing a Stop could have been meant for.
            delta = 0;
            pressed = false;
            if (got && msg.kind == MSG_UI) got = false;
            display_wake();
            if (s_screen == UI_OFF) search();
        }

        if (got && msg.kind == MSG_BLE) on_ble_msg(&msg.ble, now);
        if (got && msg.kind == MSG_UI) on_ui_event(msg.ui.ev, msg.ui.arg, now);
        int hold = on_knob(delta, pressed, now);

        keep_connected(now);
        write_to_pad(now);
        save_target(now);

        if (input || pad_ctl_active(&s_ctl)) s_active_at = now;
        if (!asleep && now - s_active_at >= (s_ctl.lost_moving ? SLEEP_LOST_MS : SLEEP_MS)) go_dark(now);
        deep_sleep_if_due(now);
        // For scripts/record.py: known, belt, speed, target.
        fbdump_set_state((uint32_t)s_ctl.have_status << 24 | (uint32_t)s_ctl.st.belt << 16 |
                         (uint32_t)s_ctl.st.speed << 8 | (uint32_t)s_ctl.target);
        if (now >= draw_at) {
            draw_at = now + SCREEN_MS;
            read_battery(now);
            draw(hold, now);
        }
    }
}

void app_main(void)
{
    s_woke_by = power_start();
    s_q = xQueueCreate(32, sizeof(msg_t));
    load_settings();

    lv_display_t *disp = display_init();
    touch_init(disp);
    haptics_start();
    knob_init();
    battery_init();
    battery_level_init(&s_battery);
    lvgl_port_lock(0);
    ui_init(on_ui);
    lvgl_port_unlock();
    fbdump_start();

    xTaskCreate(app_task, "app", 6144, NULL, 5, NULL);
    pad_ble_init(on_ble);
}
