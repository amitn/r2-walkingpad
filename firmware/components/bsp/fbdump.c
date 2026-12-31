#include "fbdump.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "lvgl.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"

#include "knob.h"      // debug input injection
#include "haptics.h"   // on-device haptics effect tuning
#include "power.h"     // deep sleep test

#define FB_W 360
#define FB_H 360

// Swallow all ESP_LOG output while we stream the binary frame.
static int silent_vprintf(const char *fmt, va_list args)
{
    (void)fmt; (void)args;
    return 0;
}

// Raw write over USB-Serial/JTAG (no VFS newline translation — binary-safe).
// Bounces through an internal-RAM buffer because the snapshot lives in PSRAM and
// usb_serial_jtag_write_bytes won't send from a PSRAM source.
static void usj_write(const void *data, size_t len)
{
    static uint8_t bounce[1024];   // internal RAM (BSS)
    const uint8_t *p = data;
    size_t off = 0;
    while (off < len) {
        size_t n = len - off;
        if (n > sizeof(bounce)) n = sizeof(bounce);
        memcpy(bounce, p + off, n);           // PSRAM/flash -> internal RAM
        size_t w = 0;
        while (w < n) {
            int k = usb_serial_jtag_write_bytes(bounce + w, n - w, pdMS_TO_TICKS(1000));
            if (k <= 0) return;                // host stalled / closed
            w += (size_t)k;
        }
        off += n;
    }
}

static volatile uint32_t s_state;

void fbdump_set_state(uint32_t state) { s_state = state; }

// Run-length encodes RGB565 pixels as pairs of little-endian u16: count, colour. The screen is mostly
// black, so this is many times smaller than the raw frame and quick enough to record a video.
static void write_rle(const uint16_t *px, size_t n)
{
    static uint16_t out[256];
    size_t k = 0;
    for (size_t i = 0; i < n;) {
        size_t run = 1;
        while (i + run < n && run < UINT16_MAX && px[i + run] == px[i]) run++;
        out[k++] = (uint16_t)run;
        out[k++] = px[i];
        i += run;
        if (k == sizeof(out) / sizeof(out[0]) || i == n) {
            usj_write(out, k * sizeof(out[0]));
            k = 0;
        }
    }
}

static void dump_now(bool rle)
{
    lvgl_port_lock(0);
    // Capture the top layer when a modal overlay (device list, provisioning,
    // members) is up; otherwise the active screen.
    lv_obj_t *top = lv_layer_top();
    lv_obj_t *target = (lv_obj_get_child_count(top) > 0) ? top : lv_screen_active();
    lv_draw_buf_t *snap = lv_snapshot_take(target, LV_COLOR_FORMAT_RGB565);
    lvgl_port_unlock();
    if (!snap) { usj_write("\n--FBERR--\n", 11); return; }

    // Redirect ESP_LOG to a no-op so no other task interleaves bytes into the
    // binary stream (level filtering alone isn't enough under heavy logging).
    vprintf_like_t prev = esp_log_set_vprintf(silent_vprintf);
    char hdr[48];
    int hn = rle ? snprintf(hdr, sizeof(hdr), "\n--FBRLE %d %d %08x--\n", FB_W, FB_H, (unsigned)s_state)
                 : snprintf(hdr, sizeof(hdr), "\n--FBDUMP %d %d RGB565--\n", FB_W, FB_H);
    usj_write(hdr, hn);
    if (rle) write_rle((const uint16_t *)snap->data, (size_t)FB_W * FB_H);
    else     usj_write(snap->data, (size_t)FB_W * FB_H * 2);
    usj_write("\n--FBEND--\n", 11);
    esp_log_set_vprintf(prev);

    lvgl_port_lock(0);
    lv_draw_buf_destroy(snap);
    lvgl_port_unlock();
}

// Serial debug console: 'S' screenshot; 'R' the same, compressed; +/- knob; p/l short press / hold;
// z deep sleep for up to 20 s, also with the cable in; haptics tuning: h/g next/prev DRV2605 effect (+play), f replay, c adopt as detent.
static void fbdump_task(void *arg)
{
    static const char *TAG = "fbdbg";
    int effect = 1;   // current haptics test effect (DRV2605 ROM 1..123)
    uint8_t c;
    for (;;) {
        if (usb_serial_jtag_read_bytes(&c, 1, pdMS_TO_TICKS(200)) != 1) continue;
        switch (c) {
        case 'S': case 's': dump_now(false);         break;
        case 'R': case 'r': dump_now(true);          break;
        case '+': case '=': knob_inject_delta(+1);   break;
        case '-': case '_': knob_inject_delta(-1);   break;
        case 'p': case 'P': knob_inject_press(100);   break;
        case 'l': case 'L': knob_inject_press(1200);  break;
        case 'z': power_request_test(20);             break;
        case 'h': effect = (effect % 123) + 1;       goto play;
        case 'g': effect = (effect + 121) % 123 + 1; goto play;
        case 'f': play: haptics_play_effect((uint8_t)effect);
                  ESP_LOGI(TAG, "haptics effect %d/123", effect);   break;
        case 'c': haptics_set_click_effect((uint8_t)effect);
                  ESP_LOGI(TAG, "detent click effect = %d", effect); break;
        default: break;
        }
    }
}

void fbdump_start(void)
{
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    cfg.rx_buffer_size = 1024;
    cfg.tx_buffer_size = 4096;
    if (usb_serial_jtag_driver_install(&cfg) == ESP_OK) {
        usb_serial_jtag_vfs_use_driver();   // route console I/O through the driver too
    }
    xTaskCreate(fbdump_task, "fbdump", 6144, NULL, 3, NULL);
}
