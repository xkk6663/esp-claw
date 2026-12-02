/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_ui_ext.h"

#include <stddef.h>
#include <stdlib.h>

#include "audio_hub.h"
#include "button_service.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"
#include "system_ui.h"

static const char *TAG = "claw_ui_ext";

#define CLAW_UI_VOLUME_STEP_PERCENT        10
#define CLAW_UI_VOLUME_REPEAT_STEP_PERCENT  5
#define CLAW_UI_VOLUME_REPEAT_DELAY_MS     400
#define CLAW_UI_VOLUME_REPEAT_PERIOD_MS    100
#define CLAW_UI_APP_STORE_ID               "app_store"

struct claw_ui_ext_t {
    claw_ui_ext_stop_display_fn stop_display;
    claw_ui_ext_app_active_fn is_app_active;
    claw_ui_ext_voice_key_fn voice_key;
    TimerHandle_t volume_repeat_timer;
    int volume_repeat_delta;
    bool mode_voice_active;
};

/* The legacy system_ui volume ops carry no user context, so one instance is active. */
static claw_ui_ext_handle_t s_active;

static esp_err_t claw_ui_ext_get_output_volume(int *out_percent)
{
    audio_mixer_handle_t mixer = NULL;

    if (!out_percent) {
        return ESP_ERR_INVALID_ARG;
    }
    if (audio_hub_get_mixer(&mixer) != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    return audio_mixer_get_output_volume(mixer, out_percent);
}

static esp_err_t claw_ui_ext_set_output_volume(int percent)
{
    audio_mixer_handle_t mixer = NULL;

    percent = (percent < 0) ? 0 : (percent > 100 ? 100 : percent);
    if (audio_hub_get_mixer(&mixer) != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    return audio_mixer_set_output_volume(mixer, percent);
}

static const system_ui_volume_ops_t s_volume_ops = {
    .get = claw_ui_ext_get_output_volume,
    .set = claw_ui_ext_set_output_volume,
};

static esp_err_t claw_ui_ext_volume_unavailable_get(int *out_percent)
{
    (void)out_percent;
    return ESP_ERR_NOT_SUPPORTED;
}

static esp_err_t claw_ui_ext_volume_unavailable_set(int percent)
{
    (void)percent;
    return ESP_ERR_NOT_SUPPORTED;
}

static const system_ui_volume_ops_t s_volume_ops_unavailable = {
    .get = claw_ui_ext_volume_unavailable_get,
    .set = claw_ui_ext_volume_unavailable_set,
};

static void claw_ui_ext_adjust_volume(int delta_percent)
{
    int volume = 0;
    esp_err_t err;

    err = claw_ui_ext_get_output_volume(&volume);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "volume adjust skipped: %s", esp_err_to_name(err));
        return;
    }

    volume += delta_percent;
    volume = (volume < 0) ? 0 : (volume > 100 ? 100 : volume);
    err = claw_ui_ext_set_output_volume(volume);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "volume set %d%% failed: %s", volume, esp_err_to_name(err));
        return;
    }

    ESP_LOGI(TAG, "volume: %d%%", volume);
    (void)system_ui_show_volume(volume);
}

static void claw_ui_ext_volume_repeat_cb(TimerHandle_t timer)
{
    claw_ui_ext_handle_t handle = s_active;

    if (!handle || handle->volume_repeat_delta == 0) {
        return;
    }
    claw_ui_ext_adjust_volume(handle->volume_repeat_delta);
    (void)xTimerChangePeriod(timer, pdMS_TO_TICKS(CLAW_UI_VOLUME_REPEAT_PERIOD_MS), 0);
}

static void claw_ui_ext_volume_repeat_start(claw_ui_ext_handle_t handle, int delta_percent)
{
    if (!handle->volume_repeat_timer) {
        handle->volume_repeat_timer = xTimerCreate("claw_vol_rep",
                                                   pdMS_TO_TICKS(CLAW_UI_VOLUME_REPEAT_DELAY_MS),
                                                   pdFALSE, NULL, claw_ui_ext_volume_repeat_cb);
        if (!handle->volume_repeat_timer) {
            ESP_LOGW(TAG, "volume repeat timer create failed");
            return;
        }
    }
    handle->volume_repeat_delta = delta_percent;
    (void)xTimerChangePeriod(handle->volume_repeat_timer,
                             pdMS_TO_TICKS(CLAW_UI_VOLUME_REPEAT_DELAY_MS), 0);
    (void)xTimerStart(handle->volume_repeat_timer, 0);
}

static void claw_ui_ext_volume_repeat_stop(claw_ui_ext_handle_t handle)
{
    handle->volume_repeat_delta = 0;
    if (handle->volume_repeat_timer) {
        (void)xTimerStop(handle->volume_repeat_timer, 0);
    }
}

static void claw_ui_ext_stop_display(claw_ui_ext_handle_t handle)
{
    if (handle->stop_display) {
        (void)handle->stop_display();
    }
}

static void claw_ui_ext_toggle_chat(claw_ui_ext_handle_t handle)
{
    if (system_ui_is_chat_visible()) {
        (void)system_ui_show_home();
        return;
    }

    esp_err_t err = system_ui_show_chat();
    if (err == ESP_OK) {
        return;
    }

    /* A Lua App owns the display session; close it first, then show chat. */
    claw_ui_ext_stop_display(handle);
    (void)system_ui_show_home();
    err = system_ui_show_chat();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "open chat failed: %s", esp_err_to_name(err));
    }
}

static void claw_ui_ext_handle_mode_key(claw_ui_ext_handle_t handle, btn_evt_t evt)
{
    if (evt == BTN_EVT_PRESS_DOWN) {
        if (system_ui_is_chat_visible()) {
            if (handle->mode_voice_active) {
                return;
            }
            if (!handle->voice_key) {
                ESP_LOGW(TAG, "MODE voice skipped: voice callback missing");
                return;
            }
            handle->mode_voice_active = true;
            handle->voice_key(true);
            return;
        }

        /* MODE outside the chat page toggles the app-management screen: open
         * it when idle, close it when App Store is already running. */
        if (handle->is_app_active && handle->is_app_active(CLAW_UI_APP_STORE_ID)) {
            claw_ui_ext_stop_display(handle);
            (void)system_ui_show_home();
            return;
        }
        if (handle->mode_voice_active) {
            handle->mode_voice_active = false;
            if (handle->voice_key) {
                handle->voice_key(false);
            }
        }
        if (!system_ui_is_home_active()) {
            claw_ui_ext_stop_display(handle);
            (void)system_ui_show_home();
        }
        (void)system_ui_show_app_store();
    } else if (evt == BTN_EVT_PRESS_UP || evt == BTN_EVT_PRESS_END) {
        if (handle->mode_voice_active) {
            handle->mode_voice_active = false;
            if (handle->voice_key) {
                handle->voice_key(false);
            }
        }
    }
}

static void claw_ui_ext_button_cb(btn_id_t id, btn_evt_t evt)
{
    claw_ui_ext_handle_t handle = s_active;

    if (!handle) {
        return;
    }

    switch (id) {
    case BTN_ID_SET:
        /* SET opens/closes the chat page; it no longer starts recording. */
        if (evt == BTN_EVT_PRESS_DOWN) {
            if (handle->mode_voice_active) {
                return;
            }
            claw_ui_ext_toggle_chat(handle);
        }
        return;
    case BTN_ID_MODE:
        claw_ui_ext_handle_mode_key(handle, evt);
        return;
    case BTN_ID_VOLDOWN:
        if (evt == BTN_EVT_PRESS_DOWN) {
            claw_ui_ext_adjust_volume(-CLAW_UI_VOLUME_STEP_PERCENT);
            claw_ui_ext_volume_repeat_start(handle, -CLAW_UI_VOLUME_REPEAT_STEP_PERCENT);
        } else if (evt == BTN_EVT_PRESS_UP || evt == BTN_EVT_PRESS_END) {
            claw_ui_ext_volume_repeat_stop(handle);
        }
        return;
    case BTN_ID_VOLUP:
        if (evt == BTN_EVT_PRESS_DOWN) {
            claw_ui_ext_adjust_volume(CLAW_UI_VOLUME_STEP_PERCENT);
            claw_ui_ext_volume_repeat_start(handle, CLAW_UI_VOLUME_REPEAT_STEP_PERCENT);
        } else if (evt == BTN_EVT_PRESS_UP || evt == BTN_EVT_PRESS_END) {
            claw_ui_ext_volume_repeat_stop(handle);
        }
        return;
    default:
        return;
    }
}

esp_err_t claw_ui_ext_create(const claw_ui_ext_config_t *config,
                             claw_ui_ext_handle_t *ret_handle)
{
    if (!config || !ret_handle) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_active) {
        return ESP_ERR_INVALID_STATE;
    }

    claw_ui_ext_handle_t handle = calloc(1, sizeof(struct claw_ui_ext_t));
    if (!handle) {
        return ESP_ERR_NO_MEM;
    }
    handle->stop_display = config->stop_display;
    handle->is_app_active = config->is_app_active;
    s_active = handle;
    *ret_handle = handle;
    return ESP_OK;
}

esp_err_t claw_ui_ext_start(claw_ui_ext_handle_t handle)
{
    if (!handle || handle != s_active) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_RETURN_ON_ERROR(system_ui_set_volume_ops(&s_volume_ops),
                        TAG, "set volume ops failed");

    button_service_set_evt_cb(claw_ui_ext_button_cb);
    esp_err_t err = button_service_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ADC button service init failed: %s", esp_err_to_name(err));
    }
    return ESP_OK;
}

esp_err_t claw_ui_ext_set_voice_key_cb(claw_ui_ext_handle_t handle,
                                       claw_ui_ext_voice_key_fn callback)
{
    if (!handle || handle != s_active) {
        return ESP_ERR_INVALID_ARG;
    }
    handle->voice_key = callback;
    return ESP_OK;
}

void claw_ui_ext_delete(claw_ui_ext_handle_t handle)
{
    if (!handle) {
        return;
    }
    if (handle == s_active) {
        button_service_set_evt_cb(NULL);
        (void)system_ui_set_volume_ops(&s_volume_ops_unavailable);
        s_active = NULL;
    }
    if (handle->volume_repeat_timer) {
        (void)xTimerStop(handle->volume_repeat_timer, 0);
        (void)xTimerDelete(handle->volume_repeat_timer, 0);
    }
    free(handle);
}
