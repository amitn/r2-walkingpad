#include "battery.h"

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"

// GPIO1, BATT_ADC in the schematic, behind a divider by two.
#define BATT_UNIT       ADC_UNIT_1
#define BATT_CHANNEL    ADC_CHANNEL_0
#define BATT_ATTEN      ADC_ATTEN_DB_12
#define DIVIDER         2
#define SAMPLES         16

static const char *TAG = "battery";

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t         s_cali;    // set last: the reader works only if everything is set up

bool battery_init(void)
{
    const adc_oneshot_unit_init_cfg_t unit = { .unit_id = BATT_UNIT };
    const adc_oneshot_chan_cfg_t chan = { .atten = BATT_ATTEN, .bitwidth = ADC_BITWIDTH_DEFAULT };
    const adc_cali_curve_fitting_config_t cali = {
        .unit_id = BATT_UNIT, .chan = BATT_CHANNEL, .atten = BATT_ATTEN, .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    esp_err_t e = adc_oneshot_new_unit(&unit, &s_adc);
    if (e == ESP_OK) e = adc_oneshot_config_channel(s_adc, BATT_CHANNEL, &chan);
    if (e == ESP_OK) e = adc_cali_create_scheme_curve_fitting(&cali, &s_cali);
    if (e != ESP_OK) ESP_LOGW(TAG, "no battery reading: %s", esp_err_to_name(e));
    return e == ESP_OK;
}

int battery_read_mv(void)
{
    if (!s_cali) return -1;
    int sum = 0;
    for (int i = 0; i < SAMPLES; i++) {
        int raw, mv;
        if (adc_oneshot_read(s_adc, BATT_CHANNEL, &raw) != ESP_OK ||
            adc_cali_raw_to_voltage(s_cali, raw, &mv) != ESP_OK) return -1;
        sum += mv;
    }
    return sum * DIVIDER / SAMPLES;
}
