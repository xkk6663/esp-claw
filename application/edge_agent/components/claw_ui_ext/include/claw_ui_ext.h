/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct claw_ui_ext_t *claw_ui_ext_handle_t;

typedef void (*claw_ui_ext_voice_key_fn)(bool pressed);
typedef esp_err_t (*claw_ui_ext_stop_display_fn)(void);
typedef bool (*claw_ui_ext_app_active_fn)(const char *app_id);

typedef struct {
    /* Close the foreground display app before the UI leaves it. */
    claw_ui_ext_stop_display_fn stop_display;
    /* Whether a launcher app with this registry id is currently running. */
    claw_ui_ext_app_active_fn is_app_active;
} claw_ui_ext_config_t;

esp_err_t claw_ui_ext_create(const claw_ui_ext_config_t *config,
                             claw_ui_ext_handle_t *ret_handle);
esp_err_t claw_ui_ext_start(claw_ui_ext_handle_t handle);
esp_err_t claw_ui_ext_set_voice_key_cb(claw_ui_ext_handle_t handle,
                                       claw_ui_ext_voice_key_fn callback);
void claw_ui_ext_delete(claw_ui_ext_handle_t handle);

#ifdef __cplusplus
}
#endif
