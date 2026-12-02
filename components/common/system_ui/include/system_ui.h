/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "system_ui_types.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t system_ui_start(const system_ui_config_t *config);
void system_ui_stop(void);
bool system_ui_is_started(void);

esp_err_t system_ui_show_home(void);
esp_err_t system_ui_show_chat(void);
esp_err_t system_ui_show_app_store(void);
bool system_ui_is_chat_visible(void);
bool system_ui_is_home_active(void);
/* Reload immediately or defer until the exclusive display session exits. */
esp_err_t system_ui_reload_home(void);
esp_err_t system_ui_set_callbacks(const system_ui_callbacks_t *callbacks, void *user_ctx);
esp_err_t system_ui_update_network(const system_ui_network_state_t *state);
esp_err_t system_ui_set_activity(bool active);
esp_err_t system_ui_show_task_panel(bool visible);
esp_err_t system_ui_refresh_tasks(void);
void system_ui_click_feedback(void);

/* Chat transcript display. Text and state are copied into the UI event queue,
 * so these calls are safe from the voice/ASR task. Role 0 = user, 1 = assistant.
 * State values mirror voice_chat_state_t (0 idle, 1 listening, 2 thinking,
 * 3 speaking, 4 error). */
typedef esp_err_t (*system_ui_chat_send_cb_t)(const char *text, void *user_ctx);

/* Optional typed-text sender. The chat keyboard calls this callback and does
 * not echo the bubble itself; the voice/agent layer delivers the user and
 * assistant text through system_ui_chat_add_text(). */
esp_err_t system_ui_set_chat_sender(system_ui_chat_send_cb_t cb, void *user_ctx);

/* Voice/TTS toggle in the left chat panel. The shell only renders the control;
 * the voice layer owns the actual enable state. */
typedef bool (*system_ui_chat_tts_get_cb_t)(void *user_ctx);
typedef esp_err_t (*system_ui_chat_tts_set_cb_t)(bool enabled, void *user_ctx);

esp_err_t system_ui_set_chat_tts_callbacks(system_ui_chat_tts_get_cb_t get,
                                           system_ui_chat_tts_set_cb_t set,
                                           void *user_ctx);

esp_err_t system_ui_chat_add_text(int role, const char *text);
/* Live ASR transcript. Repeated calls with final=false update one draft bubble
 * in place; final=true commits it to the transcript. An empty final=false call
 * clears the draft. */
esp_err_t system_ui_chat_update_stream_text(int role, const char *text, bool final);
esp_err_t system_ui_chat_set_state(int state);
esp_err_t system_ui_chat_clear(void);

/* System volume HUD. The shell owns the right-edge overlay; the audio owner
 * registers how to read/write the mixer and asks the shell to display it. */
typedef struct {
    esp_err_t (*get)(int *out_percent);
    esp_err_t (*set)(int percent);
} system_ui_volume_ops_t;

esp_err_t system_ui_set_volume_ops(const system_ui_volume_ops_t *ops);
esp_err_t system_ui_show_volume(int percent);

/* Software LCD dimming HUD. On boards without a PWM backlight channel (the
 * S31-Korvo-1 panel is hard-wired), the shell dims the framebuffer with a
 * full-screen black layer, matching the driver demo's fallback path. */
esp_err_t system_ui_show_brightness(int percent);
esp_err_t system_ui_get_brightness(int *out_percent);

typedef enum {
    SYSTEM_UI_KEY_SET = 0,
    SYSTEM_UI_KEY_MODE,
    SYSTEM_UI_KEY_VOLDOWN,
    SYSTEM_UI_KEY_VOLUP,
} system_ui_key_t;

typedef enum {
    SYSTEM_UI_KEY_EVENT_SINGLE_CLICK = 0,
    SYSTEM_UI_KEY_EVENT_LONG_PRESS,
} system_ui_key_event_t;

/* Hardware-key bridge for boards with the four ADC keys. The call is safe
 * from the button task: it posts UI work through the system UI queue. */
esp_err_t system_ui_handle_hardware_key(system_ui_key_t key, system_ui_key_event_t event);

#ifdef __cplusplus
}
#endif
