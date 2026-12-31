#include "power.h"

#include "driver/rtc_io.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "board_pins.h"
#include "display.h"
#include "haptics.h"

static const char *TAG = "power";

// All of these rest high and are pulled low when used. The ring is a switch to ground per direction.
static const struct { gpio_num_t pin; const char *name; } WAKERS[] = {
    { BOARD_PIN_BTN,       "the button" },
    { BOARD_PIN_TOUCH_INT, "a touch" },
    { BOARD_PIN_ENC_A,     "the ring" },
    { BOARD_PIN_ENC_B,     "the ring" },
};
// Left floating, the resets could restart the panel, or keep the touch chip from seeing a finger.
static const gpio_num_t HELD_HIGH[] = { BOARD_PIN_TOUCH_RST, BOARD_PIN_LCD_RST, BOARD_PIN_LCD_CS };

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static volatile int s_test;

const char *power_start(void)
{
    for (size_t i = 0; i < COUNT(HELD_HIGH); i++) gpio_hold_dis(HELD_HIGH[i]);
    for (size_t i = 0; i < COUNT(WAKERS); i++) {
        rtc_gpio_hold_dis(WAKERS[i].pin);
        rtc_gpio_deinit(WAKERS[i].pin);
    }

    uint32_t causes = esp_sleep_get_wakeup_causes();
    if (causes & BIT(ESP_SLEEP_WAKEUP_EXT1)) {
        uint64_t pins = esp_sleep_get_ext1_wakeup_status();
        for (size_t i = 0; i < COUNT(WAKERS); i++) {
            if (pins & BIT64(WAKERS[i].pin)) return WAKERS[i].name;
        }
        return "an unknown pin";
    }
    return causes & BIT(ESP_SLEEP_WAKEUP_TIMER) ? "the timer" : NULL;
}

void power_deep_sleep(int wake_after_s)
{
    // A pin that is low now would wake the chip at once, for example a ring resting on its contact.
    uint64_t mask = 0;
    for (size_t i = 0; i < COUNT(WAKERS); i++) {
        if (gpio_get_level(WAKERS[i].pin)) mask |= BIT64(WAKERS[i].pin);
        else ESP_LOGW(TAG, "%s (GPIO%d) is low and cannot wake it", WAKERS[i].name, WAKERS[i].pin);
    }
    if (!mask) return;

    display_power_down();
    haptics_standby();
    for (size_t i = 0; i < COUNT(HELD_HIGH); i++) {
        gpio_set_direction(HELD_HIGH[i], GPIO_MODE_OUTPUT);
        gpio_set_level(HELD_HIGH[i], 1);
        gpio_hold_en(HELD_HIGH[i]);
    }
    for (size_t i = 0; i < COUNT(WAKERS); i++) {
        if (!(mask & BIT64(WAKERS[i].pin))) continue;
        rtc_gpio_init(WAKERS[i].pin);
        rtc_gpio_set_direction(WAKERS[i].pin, RTC_GPIO_MODE_INPUT_ONLY);
        rtc_gpio_pulldown_dis(WAKERS[i].pin);
        rtc_gpio_pullup_en(WAKERS[i].pin);      // the board has no resistor on the touch line
    }
    ESP_ERROR_CHECK(esp_sleep_enable_ext1_wakeup_io(mask, ESP_EXT1_WAKEUP_ANY_LOW));
    if (wake_after_s > 0) ESP_ERROR_CHECK(esp_sleep_enable_timer_wakeup(wake_after_s * 1000000ULL));

    ESP_LOGI(TAG, "deep sleep");
    vTaskDelay(pdMS_TO_TICKS(50));      // lets the log out
    esp_deep_sleep_start();
}

void power_request_test(int seconds) { s_test = seconds; }

int power_take_test(void)
{
    int s = s_test;
    s_test = 0;
    return s;
}
