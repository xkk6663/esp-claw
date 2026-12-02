#include "button_service.h"

#include <inttypes.h>

#include "button_adc.h"
#include "esp_check.h"
#include "esp_log.h"
#include "iot_button.h"

static const char *TAG = "BTN_SVC";

/* ESP32-S31-Korvo-1 V1.1, ADC1_CH0 / GPIO42, 10K pull-up.
 * Measured centers: SET 260mV, MODE 759mV, VOL- 1237mV, VOL+ 1647mV.
 * The iot_button ADC device owns calibration, attenuation and debounce on S31. */
static const uint16_t s_btn_min[BTN_ID_NUM] = {180, 660, 1140, 1550};
static const uint16_t s_btn_max[BTN_ID_NUM] = {360, 860, 1340, 1750};

static button_handle_t s_btns[BTN_ID_NUM];
static btn_evt_cb_t s_evt_cb;

static const char *button_name(btn_id_t id)
{
    switch (id) {
    case BTN_ID_SET:
        return "set";
    case BTN_ID_MODE:
        return "mode";
    case BTN_ID_VOLDOWN:
        return "vol-";
    case BTN_ID_VOLUP:
        return "vol+";
    default:
        return "unknown";
    }
}

static void button_event_cb(void *button_handle, void *user_data)
{
    btn_id_t id = (btn_id_t)(intptr_t)user_data;
    button_event_t event = iot_button_get_event((button_handle_t)button_handle);
    btn_evt_t evt;

    switch (event) {
    case BUTTON_PRESS_DOWN:
        evt = BTN_EVT_PRESS_DOWN;
        break;
    case BUTTON_PRESS_UP:
        evt = BTN_EVT_PRESS_UP;
        break;
    case BUTTON_SINGLE_CLICK:
        evt = BTN_EVT_SINGLE_CLICK;
        break;
    case BUTTON_LONG_PRESS_START:
        evt = BTN_EVT_LONG_PRESS;
        break;
    case BUTTON_PRESS_END:
        evt = BTN_EVT_PRESS_END;
        break;
    default:
        return;
    }

    ESP_LOGI(TAG, "%s: %s", button_name(id), iot_button_get_event_str(event));
    if (s_evt_cb) {
        s_evt_cb(id, evt);
    }
}

esp_err_t button_service_init(void)
{
    if (s_btns[0] != NULL) {
        return ESP_OK;
    }

    const button_config_t btn_cfg = {0};
    for (int i = 0; i < BTN_ID_NUM; i++) {
        button_adc_config_t adc_cfg = {
            .adc_handle = NULL,
            .unit_id = ADC_UNIT_1,
            .adc_channel = ADC_CHANNEL_0,
            .button_index = (uint8_t)i,
            .min = s_btn_min[i],
            .max = s_btn_max[i],
        };
        esp_err_t err = iot_button_new_adc_device(&btn_cfg, &adc_cfg, &s_btns[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "ADC button %s create failed: %s",
                     button_name((btn_id_t)i), esp_err_to_name(err));
            return err;
        }

        iot_button_register_cb(s_btns[i], BUTTON_PRESS_DOWN, NULL, button_event_cb,
                               (void *)(intptr_t)i);
        iot_button_register_cb(s_btns[i], BUTTON_PRESS_UP, NULL, button_event_cb,
                               (void *)(intptr_t)i);
        iot_button_register_cb(s_btns[i], BUTTON_SINGLE_CLICK, NULL, button_event_cb,
                               (void *)(intptr_t)i);
        iot_button_register_cb(s_btns[i], BUTTON_LONG_PRESS_START, NULL, button_event_cb,
                               (void *)(intptr_t)i);
        iot_button_register_cb(s_btns[i], BUTTON_PRESS_END, NULL, button_event_cb,
                               (void *)(intptr_t)i);
    }

    ESP_LOGI(TAG, "4 ADC buttons ready via iot_button on ADC1_CH0 (SET/MODE/VOL-/VOL+)");
    return ESP_OK;
}

void button_service_set_evt_cb(btn_evt_cb_t cb)
{
    s_evt_cb = cb;
}

void button_service_deinit(void)
{
    for (int i = 0; i < BTN_ID_NUM; i++) {
        if (s_btns[i]) {
            iot_button_delete(s_btns[i]);
            s_btns[i] = NULL;
        }
    }
    s_evt_cb = NULL;
}
