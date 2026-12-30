// Rotary encoder via PCNT + push button, both polled by one task.
// From the Cast knob firmware (github.com/amitn/knobcaster); the button handling is new.
#include "knob.h"
#include "board_pins.h"
#include "haptics.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/pulse_cnt.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"

static const char *TAG = "knob";

static pcnt_unit_handle_t s_pcnt;

// This board's encoder pulses the PCNT count to +/-1 per detent and returns to 0
// (it does NOT accumulate). A fast poll task counts ONE detent per departure from
// 0 (sign = direction) and only re-arms when the count returns to 0. This rejects
// the glitchy mid-detent reversals that otherwise made one direction "chunky".
//
// NB: tried a PCNT watch-point ISR (zero idle CPU) but it regressed — edge-
// triggered, it catches the intra-detent bounce the 4ms poll naturally filters,
// so one direction's +1 got cancelled by a spurious -1 ("volume only goes down").
// The poll is proven on this hardware; keep it.
static volatile int s_enc_accum;

// The button is polled too: a new level counts after this many equal samples. An edge interrupt with a
// lock-out time can miss a press whose first edge bounces, and a press can mean Stop here.
#define BTN_SAMPLES 3

static volatile int64_t s_down_us;         // when the current press began (0 = up)
static volatile bool    s_pressed;         // a press began and was not consumed yet
static volatile int     s_injected_delta;  // detents injected via the serial console
static volatile int64_t s_injected_until;  // the serial console holds the button until then

static void poll_button(void)
{
    static int  same;
    static bool down;
    int64_t now = esp_timer_get_time();
    bool level = gpio_get_level(BOARD_PIN_BTN) == 0 || now < s_injected_until;     // active low
    same = level == down ? 0 : same + 1;
    if (same < BTN_SAMPLES) return;
    same = 0;
    down = level;
    if (down) s_pressed = true;
    s_down_us = down ? now : 0;
}

// Fast poll: one accumulated detent per departure from 0, re-armed at 0.
static void enc_task(void *arg)
{
    // Never delay 0 ticks: at low FREERTOS_HZ, pdMS_TO_TICKS(4) rounds to 0 and
    // vTaskDelay(0) only yields — the task then busy-spins, starves the idle
    // task (watchdog) and slows everything else. Clamp to >= 1 tick.
    const TickType_t poll = pdMS_TO_TICKS(4) ? pdMS_TO_TICKS(4) : 1;
    bool armed = true;
    for (;;) {
        poll_button();
        int count = 0;
        if (pcnt_unit_get_count(s_pcnt, &count) == ESP_OK) {
            if (count == 0) {
                armed = true;
            } else if (armed) {
                s_enc_accum += (count > 0) ? 1 : -1;   // sign = direction
                armed = false;
                haptics_click();   // tactile "detent" on a smooth encoder
            }
        }
        vTaskDelay(poll);
    }
}

void knob_init(void)
{
    // --- Encoder: PCNT unit with both channels for x4 decoding ---
    pcnt_unit_config_t unit_cfg = {
        .high_limit = 1000,
        .low_limit  = -1000,
    };
    ESP_ERROR_CHECK(pcnt_new_unit(&unit_cfg, &s_pcnt));

    pcnt_glitch_filter_config_t filter = { .max_glitch_ns = 5000 };
    ESP_ERROR_CHECK(pcnt_unit_set_glitch_filter(s_pcnt, &filter));

    pcnt_chan_config_t chan_a_cfg = {
        .edge_gpio_num  = BOARD_PIN_ENC_A,
        .level_gpio_num = BOARD_PIN_ENC_B,
    };
    pcnt_channel_handle_t chan_a = NULL;
    ESP_ERROR_CHECK(pcnt_new_channel(s_pcnt, &chan_a_cfg, &chan_a));
    ESP_ERROR_CHECK(pcnt_channel_set_edge_action(chan_a,
        PCNT_CHANNEL_EDGE_ACTION_DECREASE, PCNT_CHANNEL_EDGE_ACTION_INCREASE));
    ESP_ERROR_CHECK(pcnt_channel_set_level_action(chan_a,
        PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE));

    pcnt_chan_config_t chan_b_cfg = {
        .edge_gpio_num  = BOARD_PIN_ENC_B,
        .level_gpio_num = BOARD_PIN_ENC_A,
    };
    pcnt_channel_handle_t chan_b = NULL;
    ESP_ERROR_CHECK(pcnt_new_channel(s_pcnt, &chan_b_cfg, &chan_b));
    ESP_ERROR_CHECK(pcnt_channel_set_edge_action(chan_b,
        PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_DECREASE));
    ESP_ERROR_CHECK(pcnt_channel_set_level_action(chan_b,
        PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE));

    // Mechanical encoders need pull-ups; PCNT doesn't enable them, so floating
    // A/B lines would never produce clean counts.
    gpio_set_pull_mode(BOARD_PIN_ENC_A, GPIO_PULLUP_ONLY);
    gpio_set_pull_mode(BOARD_PIN_ENC_B, GPIO_PULLUP_ONLY);

    ESP_ERROR_CHECK(pcnt_unit_enable(s_pcnt));
    ESP_ERROR_CHECK(pcnt_unit_clear_count(s_pcnt));
    ESP_ERROR_CHECK(pcnt_unit_start(s_pcnt));

    // --- Button: GPIO0, active-low, polled ---
    gpio_config_t btn = {
        .pin_bit_mask = 1ULL << BOARD_PIN_BTN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&btn);

    // Priority 3: below the app task (5), which consumes the input, so that it
    // always preempts this poller; the 4ms sleep keeps it from hogging CPU.
    xTaskCreate(enc_task, "enc", 2560, NULL, 3, NULL);

    ESP_LOGI(TAG, "knob ready (A=%d B=%d btn=%d)",
             BOARD_PIN_ENC_A, BOARD_PIN_ENC_B, BOARD_PIN_BTN);
}

int knob_take_delta(void)
{
    int d = s_enc_accum;        s_enc_accum = 0;
    int inj = s_injected_delta; s_injected_delta = 0;
    return d + inj;
}

bool knob_take_pressed(void)
{
    if (!s_pressed) return false;
    s_pressed = false;
    return true;
}

int knob_held_ms(void)
{
    int64_t down = s_down_us;
    return down ? (int)((esp_timer_get_time() - down) / 1000) : 0;
}

void knob_inject_delta(int detents) { s_injected_delta += detents; }
void knob_inject_press(int ms)      { s_injected_until = esp_timer_get_time() + ms * 1000LL; }
