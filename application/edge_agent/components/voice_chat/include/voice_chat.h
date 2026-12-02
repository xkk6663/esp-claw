/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "esp_err.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    VOICE_CHAT_IDLE = 0,
    VOICE_CHAT_LISTENING,
    VOICE_CHAT_THINKING,
    VOICE_CHAT_SPEAKING,
    VOICE_CHAT_ERROR,
} voice_chat_state_t;

typedef enum {
    VOICE_CHAT_ROLE_USER = 0,
    VOICE_CHAT_ROLE_ASSISTANT,
} voice_chat_role_t;

typedef void (*voice_chat_text_cb_t)(voice_chat_role_t role, const char *text, void *user_ctx);
typedef void (*voice_chat_state_cb_t)(voice_chat_state_t state, void *user_ctx);

/* Live ASR draft. `final` commits the text into the transcript; when it is
 * false the UI should keep one editable draft bubble and update it in place.
 * Calls come from the voice task, never from the WebSocket callback. */
typedef void (*voice_chat_partial_text_cb_t)(const char *text, bool final, void *user_ctx);

/**
 * @brief Start the on-device voice loop.
 *
 *        Hold GPIO0 (BOOT) to record up to 10 s, release (or 600 ms silence)
 *        to run ASR -> agent -> sentence-level TTS -> playback.
 *        Keys come from app_config (NVS), so nothing is compiled into the
 *        firmware.
 */
esp_err_t voice_chat_start(void);

/** @brief Register callbacks for transcript text and voice state changes. */
esp_err_t voice_chat_register_text_callback(voice_chat_text_cb_t cb, void *user_ctx);
esp_err_t voice_chat_register_state_callback(voice_chat_state_cb_t cb, void *user_ctx);

/** @brief Register the live ASR draft/commit callback used by the chat UI. */
esp_err_t voice_chat_register_partial_text_callback(voice_chat_partial_text_cb_t cb,
                                                    void *user_ctx);

/** @brief Stop the voice tasks and playback. */
void voice_chat_stop(void);

/** @brief Current state, for UI / capability status. */
voice_chat_state_t voice_chat_get_state(void);
const char *voice_chat_state_name(voice_chat_state_t state);

/** @brief Start recording (same path as pressing BOOT). */
esp_err_t voice_chat_begin(void);

/** @brief Finish recording and run the ASR/agent/TTS turn asynchronously. */
esp_err_t voice_chat_end(void);

/** @brief Interrupt playback immediately. */
void voice_chat_interrupt(void);

/** @brief Enable/disable TTS for subsequent replies. Text replies are still
 *         delivered to the UI when TTS is off. */
void voice_chat_set_tts_enabled(bool enabled);
bool voice_chat_get_tts_enabled(void);

/**
 * @brief Submit a typed text turn without recording/ASR.
 *
 *        The turn uses the same agent session and TTS path as a voice turn,
 *        but skips capture and speech recognition. It is asynchronous: the
 *        user and assistant bubbles are delivered through the registered
 *        text callback.
 *
 * @return ESP_OK when the turn was queued, ESP_ERR_INVALID_STATE when the
 *         voice loop is busy/not running.
 */
esp_err_t voice_chat_submit_text(const char *text);

#ifdef __cplusplus
}
#endif
