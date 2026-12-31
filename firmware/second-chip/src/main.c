// The second chip has nothing to do here, but with the factory's Bluetooth speaker firmware it keeps
// running and drains the battery. This one goes to deep sleep and sets nothing to wake it, so only
// power or a reset starts it again, and then it goes back to sleep.
// The idea is from github.com/svwhisper/lyngdorf-secondary-sleep (MIT).
#include "esp_log.h"
#include "esp_sleep.h"

void app_main(void)
{
    ESP_LOGI("second-chip", "nothing to do, sleeping until the next reset");
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    esp_deep_sleep_start();
}
