/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * 端侧语音闭环：按住 BOOT 说话（或 Lua/HTTP 触发）→ ASR → 端侧 Agent → TTS → 播放。
 * 不经过任何自建服务器；密钥来自 app_config（NVS）。
 *
 * 状态机：IDLE -> LISTENING -> THINKING -> SPEAKING -> IDLE
 * - VAD：检测到说话后，静音 600 ms 自动结束录音
 * - 打断：SPEAKING 时按 BOOT 立即停止播放
 * - 短回复整段 TTS，长回复按句合成，避免逐句 HTTP 请求造成长停顿
 */

#include "voice_chat.h"

#include "app_claw.h"
#include "app_config.h"
#include "audio_hub.h"
#include "audio_playback.h"
#include "cJSON.h"
#include "claw_cap.h"
#include "claw_core.h"
#include "claw_paths.h"
#include "driver/gpio.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_websocket_client.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "voice_chat"

/* GPIO0 is the BOOT key on many boards, but on ESP32-S31-Korvo-1 it is also
 * the shared I2C SDA line used by touch, audio codec, and camera. Reconfiguring
 * it as a pulled-up input breaks the I2C bus and freezes the touch/UI path.
 * Keep PTT disabled here; voice is still available from the Voice app and
 * voice_chat_begin/end capabilities. */
#define VOICE_CHAT_PTT_ENABLED 0
#define PTT_GPIO GPIO_NUM_NC
#define SAMPLE_RATE 16000
#define BITS_PER_SAMPLE 16
#define CHANNELS 1
#define MAX_RECORD_SECONDS 10
#define MAX_PCM_BYTES (SAMPLE_RATE * (BITS_PER_SAMPLE / 8) * CHANNELS * MAX_RECORD_SECONDS)
#define READ_CHUNK_BYTES 640                 /* 20 ms @ 16 kHz mono 16-bit */
#define MIN_RECORD_BYTES (SAMPLE_RATE * 2 / 4) /* 0.25 s */
#define HTTP_TIMEOUT_MS 15000
#define TTS_HTTP_TIMEOUT_MS 30000
#define AGENT_TIMEOUT_MS 120000
#define TTS_MAX_CHARS 400
#define TTS_MAX_BYTES (TTS_MAX_CHARS * 3)
/* Keep long replies in sentence-sized chunks, but never split at a comma:
 * every extra TTS request adds several seconds of silence on this device. */
#define TTS_SENTENCE_MAX TTS_MAX_BYTES
#define VAD_RMS_THRESHOLD 500
#define VAD_MIN_SPEECH_FRAMES 5
#define VAD_SILENCE_FRAMES 30                /* 30 * 20 ms = 600 ms */
#define BUTTON_DEBOUNCE_MS 30

typedef struct {
    audio_mixer_track_handle_t track;
    audio_playback_handle_t player;
    uint8_t *pcm;          /* MAX_PCM_BYTES, PSRAM */
    uint8_t *wav;          /* MAX_PCM_BYTES + 44, PSRAM */
    uint8_t *body;         /* multipart, PSRAM */
    uint32_t request_seq;
    volatile voice_chat_state_t state;
    volatile bool interrupt;
    volatile bool running;
    TaskHandle_t task;
    bool caps_stack;
    QueueHandle_t cmd_q;
    audio_capture_sub_handle_t sub;
    size_t rec_bytes;
    TickType_t rec_start;
    volatile bool ptt_active;
    volatile bool tts_enabled;

    /* DashScope Paraformer real-time ASR over WebSocket. */
    esp_websocket_client_handle_t ws;
    volatile bool ws_connected;
    volatile bool ws_run_sent;
    volatile bool asr_stream_ready;
    volatile bool asr_finished;
    volatile bool asr_failed;
    volatile bool asr_dirty;
    size_t asr_sent;
} voice_ctx_t;

typedef enum {
    VOICE_CMD_BEGIN = 1,
    VOICE_CMD_END,
    VOICE_CMD_INTERRUPT,
} voice_cmd_t;

static voice_ctx_t s_voice = {.tts_enabled = true};
static volatile bool s_text_busy;
static int s_vad_speech_frames;
static int s_vad_silence_frames;
static voice_chat_text_cb_t s_text_cb;
static void *s_text_cb_ctx;
static voice_chat_partial_text_cb_t s_partial_text_cb;
static void *s_partial_text_cb_ctx;
static voice_chat_state_cb_t s_state_cb;
static void *s_state_cb_ctx;

esp_err_t voice_chat_register_text_callback(voice_chat_text_cb_t cb, void *user_ctx)
{
    s_text_cb = cb;
    s_text_cb_ctx = user_ctx;
    return ESP_OK;
}

esp_err_t voice_chat_register_state_callback(voice_chat_state_cb_t cb, void *user_ctx)
{
    s_state_cb = cb;
    s_state_cb_ctx = user_ctx;
    return ESP_OK;
}

esp_err_t voice_chat_register_partial_text_callback(voice_chat_partial_text_cb_t cb,
                                                    void *user_ctx)
{
    s_partial_text_cb = cb;
    s_partial_text_cb_ctx = user_ctx;
    return ESP_OK;
}

static void sanitize_for_display(const char *in, char *out, size_t out_size);

static void notify_text(voice_chat_role_t role, const char *text)
{
    char clean[TTS_MAX_CHARS * 3 + 1];
    if (s_text_cb && text && text[0]) {
        sanitize_for_display(text, clean, sizeof(clean));
        s_text_cb(role, clean, s_text_cb_ctx);
    }
}

static void set_state(voice_chat_state_t state, const char *why)
{
    s_voice.state = state;
    ESP_LOGI(TAG, "state=%s (%s)", voice_chat_state_name(state), why ? why : "");
    if (s_state_cb) {
        s_state_cb(state, s_state_cb_ctx);
    }
}

static void *ps_malloc(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

/* ------------------------------------------------------------------ HTTP */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} buf_t;

static esp_err_t buf_append(buf_t *b, const void *src, size_t n)
{
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 8192;
        while (cap < b->len + n) {
            cap *= 2;
        }
        char *p = ps_malloc(cap);
        if (!p) {
            return ESP_ERR_NO_MEM;
        }
        if (b->data) {
            memcpy(p, b->data, b->len);
            free(b->data);
        }
        b->data = p;
        b->cap = cap;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return ESP_OK;
}

static void stop_playback(void);
static bool voice_cmd_send(voice_cmd_t cmd);

static esp_err_t http_post(const char *url, const char *auth, const char *ctype,
                           const uint8_t *body, size_t body_len, int timeout_ms,
                           buf_t *out, int *status)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = timeout_ms,
        .buffer_size = 4096,
        .buffer_size_tx = 4096,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        return ESP_ERR_NO_MEM;
    }

    esp_http_client_set_header(client, "Content-Type", ctype);
    if (auth && auth[0]) {
        esp_http_client_set_header(client, "Authorization", auth);
    }

    esp_err_t err = esp_http_client_open(client, (int)body_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP open failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return err;
    }

    size_t sent = 0;
    while (sent < body_len) {
        int w = esp_http_client_write(client, (const char *)(body + sent), (int)(body_len - sent));
        if (w <= 0) {
            err = ESP_FAIL;
            goto done;
        }
        sent += (size_t)w;
    }

    esp_http_client_fetch_headers(client);
    uint8_t tmp[2048];
    int n;
    while ((n = esp_http_client_read(client, (char *)tmp, sizeof(tmp))) > 0) {
        err = buf_append(out, tmp, (size_t)n);
        if (err != ESP_OK) {
            goto done;
        }
    }
    if (status) {
        *status = esp_http_client_get_status_code(client);
    }

done:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return err;
}

static esp_err_t http_get(const char *url, int timeout_ms, buf_t *out, int *status)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = timeout_ms,
        .buffer_size = 4096,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        esp_http_client_cleanup(client);
        return err;
    }
    esp_http_client_fetch_headers(client);
    uint8_t tmp[2048];
    int n;
    while ((n = esp_http_client_read(client, (char *)tmp, sizeof(tmp))) > 0) {
        err = buf_append(out, tmp, (size_t)n);
        if (err != ESP_OK) {
            goto done;
        }
    }
    if (status) {
        *status = esp_http_client_get_status_code(client);
    }
done:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return err;
}

/* ------------------------------------------------------------------ WAV */

static void wav_header(uint8_t *h, uint32_t data_bytes)
{
    uint32_t riff = 36 + data_bytes;
    uint32_t fmt_size = 16;
    uint16_t fmt = 1, channels = CHANNELS, block_align = CHANNELS * (BITS_PER_SAMPLE / 8);
    uint32_t rate = SAMPLE_RATE, byte_rate = SAMPLE_RATE * block_align;
    uint16_t bits = BITS_PER_SAMPLE;
    uint32_t data_tag = data_bytes;

    memcpy(h + 0, "RIFF", 4);
    memcpy(h + 4, &riff, 4);
    memcpy(h + 8, "WAVE", 4);
    memcpy(h + 12, "fmt ", 4);
    memcpy(h + 16, &fmt_size, 4);
    memcpy(h + 20, &fmt, 2);
    memcpy(h + 22, &channels, 2);
    memcpy(h + 24, &rate, 4);
    memcpy(h + 28, &byte_rate, 4);
    memcpy(h + 32, &block_align, 2);
    memcpy(h + 34, &bits, 2);
    memcpy(h + 36, "data", 4);
    memcpy(h + 40, &data_tag, 4);
}

/*
 * DashScope streaming WAV responses can advertise a 0x7fffffff data size.
 * The file itself ends at EOF, so rewrite the RIFF/data lengths to the
 * actual byte count before handing the file to the player.
 */
static void wav_fix_streaming_header(uint8_t *buf, size_t len)
{
    if (len < 44 || memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WAVE", 4) != 0) {
        return;
    }

    uint32_t riff_size = (uint32_t)(len - 8);
    memcpy(buf + 4, &riff_size, 4);

    size_t off = 12;
    while (off + 8 <= len) {
        uint32_t chunk_size = 0;
        memcpy(&chunk_size, buf + off + 4, 4);
        if (memcmp(buf + off, "data", 4) == 0) {
            uint32_t actual = (uint32_t)(len - off - 8);
            memcpy(buf + off + 4, &actual, 4);
            return;
        }
        size_t next = off + 8 + (size_t)chunk_size + (chunk_size & 1U);
        if (next <= off || next > len) {
            return;
        }
        off = next;
    }
}

typedef struct {
    size_t data_off;
    size_t data_len;
    uint32_t sample_rate;
    uint16_t channels;
    uint16_t bits;
    uint16_t format;
} wav_info_t;

static bool wav_parse(const uint8_t *buf, size_t len, wav_info_t *info)
{
    if (!buf || len < 12 || memcmp(buf, "RIFF", 4) != 0 ||
        memcmp(buf + 8, "WAVE", 4) != 0) {
        return false;
    }

    bool have_fmt = false;
    memset(info, 0, sizeof(*info));
    size_t off = 12;
    while (off + 8 <= len) {
        uint32_t chunk_size = 0;
        memcpy(&chunk_size, buf + off + 4, 4);
        if (memcmp(buf + off, "fmt ", 4) == 0 && chunk_size >= 16 &&
            off + 8 + 16 <= len) {
            memcpy(&info->format, buf + off + 8, 2);
            memcpy(&info->channels, buf + off + 10, 2);
            memcpy(&info->sample_rate, buf + off + 12, 4);
            memcpy(&info->bits, buf + off + 22, 2);
            have_fmt = true;
        } else if (memcmp(buf + off, "data", 4) == 0 && have_fmt) {
            info->data_off = off + 8;
            size_t available = len - info->data_off;
            info->data_len = chunk_size <= available ? chunk_size : available;
            return info->data_len > 0;
        }
        size_t next = off + 8 + (size_t)chunk_size + (chunk_size & 1U);
        if (next <= off || next > len) {
            return false;
        }
        off = next;
    }
    return false;
}

/*
 * Player/mixer output is 16 kHz mono 16-bit. Canonicalize the TTS WAV to that
 * format so the player never sees a streaming placeholder or a 24 kHz source.
 * Takes ownership of *buf and replaces it on success.
 */
static bool wav_prepare_16k(uint8_t **buf, size_t *len)
{
    wav_info_t info;
    if (!buf || !len || !wav_parse(*buf, *len, &info)) {
        return false;
    }
    if (info.format != 1 || info.channels != 1 || info.bits != 16 ||
        info.sample_rate == 0 || info.sample_rate > 48000) {
        return false;
    }

    size_t src_frames = info.data_len / 2;
    size_t dst_frames = info.sample_rate == SAMPLE_RATE
                            ? src_frames
                            : (size_t)((uint64_t)src_frames * SAMPLE_RATE / info.sample_rate);
    size_t dst_bytes = dst_frames * 2;
    uint8_t *out = ps_malloc(44 + dst_bytes);
    if (!out) {
        return false;
    }
    wav_header(out, (uint32_t)dst_bytes);

    const int16_t *src = (const int16_t *)(*buf + info.data_off);
    int16_t *dst = (int16_t *)(out + 44);
    if (info.sample_rate == SAMPLE_RATE) {
        memcpy(dst, src, dst_bytes);
    } else {
        double step = (double)info.sample_rate / (double)SAMPLE_RATE;
        for (size_t i = 0; i < dst_frames; i++) {
            double pos = (double)i * step;
            size_t idx = (size_t)pos;
            double frac = pos - (double)idx;
            int32_t a = idx < src_frames ? src[idx] : 0;
            int32_t b = idx + 1 < src_frames ? src[idx + 1] : a;
            int32_t v = a + (int32_t)((b - a) * frac);
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            dst[i] = (int16_t)v;
        }
    }

    ESP_LOGI(TAG, "TTS wav %u Hz %u B -> %u Hz %u B",
             (unsigned)info.sample_rate, (unsigned)*len,
             (unsigned)SAMPLE_RATE, (unsigned)(44 + dst_bytes));
    free(*buf);
    *buf = out;
    *len = 44 + dst_bytes;
    return true;
}

/* ------------------------------------------------------------------ ASR */

static esp_err_t transcribe(const app_config_t *cfg, const uint8_t *pcm, size_t pcm_len,
                            char *text, size_t text_size)
{
    const char *boundary = "----espclawvoice";
    size_t wav_len = pcm_len + 44;
    if (!s_voice.wav || wav_len > MAX_PCM_BYTES + 44) {
        return ESP_ERR_INVALID_SIZE;
    }
    wav_header(s_voice.wav, (uint32_t)pcm_len);
    memcpy(s_voice.wav + 44, pcm, pcm_len);

    char head[512];
    int head_len = snprintf(head, sizeof(head),
                            "--%s\r\nContent-Disposition: form-data; name=\"model\"\r\n\r\n%s\r\n"
                            "--%s\r\nContent-Disposition: form-data; name=\"language\"\r\n\r\n%s\r\n"
                            "--%s\r\nContent-Disposition: form-data; name=\"file\"; filename=\"audio.wav\"\r\n"
                            "Content-Type: audio/wav\r\n\r\n",
                            boundary, cfg->asr_model[0] ? cfg->asr_model : "FunAudioLLM/SenseVoiceSmall",
                            boundary, cfg->asr_language[0] ? cfg->asr_language : "zh",
                            boundary);
    if (head_len <= 0 || (size_t)head_len >= sizeof(head)) {
        return ESP_ERR_INVALID_SIZE;
    }
    char tail[64];
    int tail_len = snprintf(tail, sizeof(tail), "\r\n--%s--\r\n", boundary);

    size_t body_len = (size_t)head_len + wav_len + (size_t)tail_len;
    if (!s_voice.body || body_len > MAX_PCM_BYTES + 1024) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(s_voice.body, head, (size_t)head_len);
    memcpy(s_voice.body + head_len, s_voice.wav, wav_len);
    memcpy(s_voice.body + head_len + wav_len, tail, (size_t)tail_len);

    char url[384];
    snprintf(url, sizeof(url), "%s/audio/transcriptions",
             cfg->asr_base_url[0] ? cfg->asr_base_url : "https://api.siliconflow.cn/v1");
    char auth[APP_CONFIG_STR_LEN + 8];
    snprintf(auth, sizeof(auth), "Bearer %s", cfg->asr_api_key);
    char ctype[64];
    snprintf(ctype, sizeof(ctype), "multipart/form-data; boundary=%s", boundary);

    buf_t resp = {0};
    int status = 0;
    esp_err_t err = http_post(url, auth, ctype, s_voice.body, body_len, HTTP_TIMEOUT_MS, &resp, &status);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ASR request failed: %s", esp_err_to_name(err));
        free(resp.data);
        return err;
    }
    if (status != 200 || !resp.data) {
        ESP_LOGE(TAG, "ASR HTTP %d: %.120s", status, resp.data ? resp.data : "");
        free(resp.data);
        return ESP_FAIL;
    }

    cJSON *root = cJSON_Parse(resp.data);
    if (!root) {
        ESP_LOGE(TAG, "ASR response parse failed: %.160s", resp.data);
        free(resp.data);
        return ESP_FAIL;
    }
    free(resp.data);
    const cJSON *jt = cJSON_GetObjectItemCaseSensitive(root, "text");
    bool ok = cJSON_IsString(jt) && jt->valuestring && jt->valuestring[0];
    if (ok) {
        snprintf(text, text_size, "%s", jt->valuestring);
    }
    cJSON_Delete(root);
    return ok ? ESP_OK : ESP_FAIL;
}


/* ------------------------------------------------------- streaming ASR */

#define ASR_WS_URL "wss://dashscope.aliyuncs.com/api-ws/v1/inference"
#define ASR_WS_RX_MAX 16384
#define ASR_STREAM_MODEL "paraformer-realtime-v2"
#define ASR_TEXT_MAX (TTS_MAX_CHARS * 2 + 2)

static SemaphoreHandle_t s_asr_lock;
static char s_asr_task_id[48];
static char s_asr_model[64];
static char s_asr_language[24];
static char s_asr_final[ASR_TEXT_MAX];
static char s_asr_partial[ASR_TEXT_MAX];
static char s_asr_rx[ASR_WS_RX_MAX];
static size_t s_asr_rx_len;
static char s_asr_ws_headers[APP_CONFIG_STR_LEN + 64];
static char s_asr_ws_uri[APP_CONFIG_STR_LEN];
static char s_asr_last_draft[ASR_TEXT_MAX];
static TickType_t s_asr_last_publish_tick;

static const char *asr_stream_key(const app_config_t *cfg)
{
    if (atoi(cfg->asr_enabled) == 0) {
        return NULL;
    }
    if (cfg->asr_api_key[0] &&
        (strstr(cfg->asr_base_url, "dashscope") ||
         strstr(cfg->asr_base_url, "maas.aliyuncs.com") ||
         strncmp(cfg->asr_base_url, "wss://", 6) == 0)) {
        return cfg->asr_api_key;
    }
    if (cfg->tts_api_key[0] &&
        (!cfg->tts_base_url[0] || strstr(cfg->tts_base_url, "dashscope") ||
         strstr(cfg->tts_base_url, "maas.aliyuncs.com"))) {
        return cfg->tts_api_key;
    }
    return NULL;
}

static bool asr_stream_available(const app_config_t *cfg)
{
    return asr_stream_key(cfg) != NULL;
}

static void asr_emit_text(const char *raw, bool final)
{
    char clean[TTS_MAX_CHARS * 3 + 1];
    if (!raw) {
        raw = "";
    }
    sanitize_for_display(raw, clean, sizeof(clean));
    if (s_partial_text_cb) {
        s_partial_text_cb(clean, final, s_partial_text_cb_ctx);
    } else if (final && clean[0]) {
        notify_text(VOICE_CHAT_ROLE_USER, clean);
    }
}

static void asr_publish_draft(void)
{
    if (!s_voice.asr_dirty) {
        return;
    }
    if (!s_asr_lock) {
        return;
    }
    TickType_t now = xTaskGetTickCount();
    if (s_asr_last_publish_tick &&
        pdTICKS_TO_MS(now - s_asr_last_publish_tick) < 80) {
        return;
    }
    s_asr_last_publish_tick = now;

    char raw[ASR_TEXT_MAX];
    xSemaphoreTake(s_asr_lock, portMAX_DELAY);
    s_voice.asr_dirty = false;
    size_t used = strlcpy(raw, s_asr_final, sizeof(raw));
    if (used < sizeof(raw) - 1) {
        strlcpy(raw + used, s_asr_partial, sizeof(raw) - used);
    }
    xSemaphoreGive(s_asr_lock);

    if (!raw[0] || strcmp(raw, s_asr_last_draft) == 0) {
        return;
    }
    strlcpy(s_asr_last_draft, raw, sizeof(s_asr_last_draft));
    asr_emit_text(raw, false);
}

static void asr_get_final(char *out, size_t out_size)
{
    if (!out || !out_size) {
        return;
    }
    out[0] = '\0';
    if (!s_asr_lock) {
        return;
    }
    xSemaphoreTake(s_asr_lock, portMAX_DELAY);
    if (s_asr_final[0]) {
        strlcpy(out, s_asr_final, out_size);
    } else {
        strlcpy(out, s_asr_partial, out_size);
    }
    xSemaphoreGive(s_asr_lock);
}

static void asr_ws_handle_json(const char *json)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) {
        ESP_LOGW(TAG, "ASR ws: bad JSON: %.80s", json ? json : "");
        return;
    }

    const cJSON *header = cJSON_GetObjectItemCaseSensitive(root, "header");
    const cJSON *jevent = cJSON_GetObjectItemCaseSensitive(header, "event");
    const char *event = cJSON_IsString(jevent) ? jevent->valuestring : "";

    if (strcmp(event, "task-started") == 0) {
        s_voice.asr_stream_ready = true;
        ESP_LOGI(TAG, "ASR stream ready");
    } else if (strcmp(event, "result-generated") == 0) {
        const cJSON *payload = cJSON_GetObjectItemCaseSensitive(root, "payload");
        const cJSON *output = cJSON_GetObjectItemCaseSensitive(payload, "output");
        const cJSON *sentence = cJSON_GetObjectItemCaseSensitive(output, "sentence");
        const cJSON *jtext = cJSON_GetObjectItemCaseSensitive(sentence, "text");
        const cJSON *jend = cJSON_GetObjectItemCaseSensitive(sentence, "sentence_end");
        const cJSON *jheart = cJSON_GetObjectItemCaseSensitive(sentence, "heartbeat");
        if (!cJSON_IsString(jtext) || !jtext->valuestring[0]) {
            cJSON_Delete(root);
            return;
        }
        if (cJSON_IsTrue(jheart)) {
            cJSON_Delete(root);
            return;
        }
        const char *text = jtext->valuestring;
        bool sentence_end = cJSON_IsTrue(jend);
        if (s_asr_lock) {
            xSemaphoreTake(s_asr_lock, portMAX_DELAY);
            if (sentence_end) {
                size_t used = strlen(s_asr_final);
                if (used < sizeof(s_asr_final) - 1) {
                    size_t n = strlen(text);
                    if (n > sizeof(s_asr_final) - 1 - used) {
                        n = sizeof(s_asr_final) - 1 - used;
                    }
                    memcpy(s_asr_final + used, text, n);
                    s_asr_final[used + n] = '\0';
                }
                s_asr_partial[0] = '\0';
            } else {
                strlcpy(s_asr_partial, text, sizeof(s_asr_partial));
            }
            s_voice.asr_dirty = true;
            xSemaphoreGive(s_asr_lock);
        }
    } else if (strcmp(event, "task-finished") == 0) {
        s_voice.asr_finished = true;
        s_voice.asr_stream_ready = false;
        s_voice.asr_dirty = true;
        ESP_LOGI(TAG, "ASR stream finished");
    } else if (strcmp(event, "task-failed") == 0) {
        const cJSON *jcode = cJSON_GetObjectItemCaseSensitive(header, "error_code");
        const cJSON *jmsg = cJSON_GetObjectItemCaseSensitive(header, "error_message");
        s_voice.asr_failed = true;
        s_voice.asr_stream_ready = false;
        ESP_LOGE(TAG, "ASR task failed: %s %s",
                 cJSON_IsString(jcode) ? jcode->valuestring : "",
                 cJSON_IsString(jmsg) ? jmsg->valuestring : "");
    }

    cJSON_Delete(root);
}

static void asr_ws_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    if (!s_voice.ws) {
        return;
    }

    switch ((esp_websocket_event_id_t)id) {
    case WEBSOCKET_EVENT_CONNECTED:
        s_voice.ws_connected = true;
        ESP_LOGI(TAG, "ASR ws connected");
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
        s_voice.ws_connected = false;
        if (!s_voice.asr_finished) {
            s_voice.asr_failed = true;
        }
        break;
    case WEBSOCKET_EVENT_ERROR:
        s_voice.ws_connected = false;
        if (!s_voice.asr_finished) {
            s_voice.asr_failed = true;
        }
        ESP_LOGW(TAG, "ASR ws error");
        break;
    case WEBSOCKET_EVENT_DATA: {
        esp_websocket_event_data_t *evt = (esp_websocket_event_data_t *)data;
        if (!evt || !evt->data_ptr || evt->data_len <= 0) {
            break;
        }
        if (evt->op_code != 0x1 && evt->op_code != 0x2) {
            break;
        }
        if (evt->payload_offset == 0) {
            s_asr_rx_len = 0;
        }
        if (s_asr_rx_len + (size_t)evt->data_len >= sizeof(s_asr_rx)) {
            s_asr_rx_len = 0;
            ESP_LOGW(TAG, "ASR ws rx overflow");
            break;
        }
        memcpy(s_asr_rx + s_asr_rx_len, evt->data_ptr, (size_t)evt->data_len);
        s_asr_rx_len += (size_t)evt->data_len;
        if (evt->payload_offset + evt->data_len >= evt->payload_len || evt->fin) {
            s_asr_rx[s_asr_rx_len] = '\0';
            asr_ws_handle_json(s_asr_rx);
            s_asr_rx_len = 0;
        }
        break;
    }
    default:
        break;
    }
}

static void asr_stream_stop(void)
{
    esp_websocket_client_handle_t ws = s_voice.ws;
    s_voice.ws = NULL;
    s_voice.ws_connected = false;
    s_voice.ws_run_sent = false;
    s_voice.asr_stream_ready = false;
    s_voice.asr_finished = false;
    s_voice.asr_failed = false;
    s_voice.asr_dirty = false;
    s_voice.asr_sent = 0;
    if (ws) {
        esp_websocket_client_stop(ws);
        esp_websocket_client_destroy(ws);
    }
}

static bool asr_stream_begin(const app_config_t *cfg)
{
    const char *key = asr_stream_key(cfg);
    if (!key) {
        asr_stream_stop();
        return false;
    }
    asr_stream_stop();

    if (!s_asr_lock) {
        s_asr_lock = xSemaphoreCreateMutex();
        if (!s_asr_lock) {
            ESP_LOGE(TAG, "ASR stream lock failed");
            return false;
        }
    }

    s_asr_final[0] = '\0';
    s_asr_partial[0] = '\0';
    s_asr_last_draft[0] = '\0';
    s_asr_last_publish_tick = 0;
    s_asr_rx_len = 0;
    s_voice.ws_connected = false;
    s_voice.ws_run_sent = false;
    s_voice.asr_stream_ready = false;
    s_voice.asr_finished = false;
    s_voice.asr_failed = false;
    s_voice.asr_dirty = false;
    s_voice.asr_sent = 0;

    /* Capture is always 16 kHz mono; pin the model so a stale 8 kHz entry in
     * the existing file-ASR config cannot produce an invalid run-task. */
    strlcpy(s_asr_model, ASR_STREAM_MODEL, sizeof(s_asr_model));
    strlcpy(s_asr_language, cfg->asr_language, sizeof(s_asr_language));

    uint32_t a = esp_random();
    uint32_t b = esp_random();
    snprintf(s_asr_task_id, sizeof(s_asr_task_id),
             "%08lx-%04lx-4%03lx-%04lx-%08lx%04lx",
             (unsigned long)a, (unsigned long)((b >> 16) & 0xffff),
             (unsigned long)(b & 0x0fff), (unsigned long)(((a >> 8) & 0x3fff) | 0x8000),
             (unsigned long)esp_random(), (unsigned long)(esp_random() & 0xffff));

    snprintf(s_asr_ws_headers, sizeof(s_asr_ws_headers),
             "Authorization: Bearer %s\r\nUser-Agent: esp-claw\r\n", key);

    strlcpy(s_asr_ws_uri,
            (strncmp(cfg->asr_base_url, "wss://", 6) == 0) ? cfg->asr_base_url : ASR_WS_URL,
            sizeof(s_asr_ws_uri));
    esp_websocket_client_config_t wc = {
        .uri = s_asr_ws_uri,
        .headers = s_asr_ws_headers,
        .disable_auto_reconnect = true,
        .reconnect_timeout_ms = 1000,
        .network_timeout_ms = 10000,
        .buffer_size = 4096,
        .task_stack = 16384,
        .task_prio = 5,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .transport = WEBSOCKET_TRANSPORT_OVER_SSL,
    };

    s_voice.ws = esp_websocket_client_init(&wc);
    if (!s_voice.ws) {
        ESP_LOGE(TAG, "ASR ws init failed");
        return false;
    }
    if (esp_websocket_register_events(s_voice.ws, WEBSOCKET_EVENT_ANY, asr_ws_event, NULL) != ESP_OK) {
        ESP_LOGE(TAG, "ASR ws register failed");
        esp_websocket_client_destroy(s_voice.ws);
        s_voice.ws = NULL;
        return false;
    }
    if (esp_websocket_client_start(s_voice.ws) != ESP_OK) {
        ESP_LOGE(TAG, "ASR ws start failed");
        esp_websocket_client_destroy(s_voice.ws);
        s_voice.ws = NULL;
        return false;
    }

    ESP_LOGI(TAG, "ASR stream opening (%s)", s_asr_model);
    return true;
}

static bool asr_stream_send_run(void)
{
    if (!s_voice.ws || !s_voice.ws_connected || s_voice.ws_run_sent) {
        return s_voice.ws_run_sent;
    }

    cJSON *root = cJSON_CreateObject();
    cJSON *header = cJSON_CreateObject();
    cJSON *payload = cJSON_CreateObject();
    cJSON *params = cJSON_CreateObject();
    cJSON *input = cJSON_CreateObject();
    if (!root || !header || !payload || !params || !input) {
        cJSON_Delete(root);
        cJSON_Delete(header);
        cJSON_Delete(payload);
        cJSON_Delete(params);
        cJSON_Delete(input);
        return false;
    }

    cJSON_AddStringToObject(header, "action", "run-task");
    cJSON_AddStringToObject(header, "task_id", s_asr_task_id);
    cJSON_AddStringToObject(header, "streaming", "duplex");
    cJSON_AddItemToObject(root, "header", header);
    cJSON_AddStringToObject(payload, "task_group", "audio");
    cJSON_AddStringToObject(payload, "task", "asr");
    cJSON_AddStringToObject(payload, "function", "recognition");
    cJSON_AddStringToObject(payload, "model", s_asr_model);
    cJSON_AddItemToObject(payload, "input", input);
    cJSON_AddStringToObject(params, "format", "pcm");
    cJSON_AddNumberToObject(params, "sample_rate", SAMPLE_RATE);
    cJSON_AddBoolToObject(params, "disfluency_removal_enabled", false);
    cJSON_AddBoolToObject(params, "punctuation_prediction_enabled", true);
    cJSON_AddBoolToObject(params, "inverse_text_normalization_enabled", true);
    cJSON_AddBoolToObject(params, "semantic_punctuation_enabled", false);
    cJSON_AddNumberToObject(params, "max_sentence_silence", 500);
    if (s_asr_language[0] && strcmp(s_asr_language, "auto") != 0) {
        cJSON *hints = cJSON_CreateArray();
        if (hints) {
            cJSON_AddItemToArray(hints, cJSON_CreateString(s_asr_language));
            cJSON_AddItemToObject(params, "language_hints", hints);
        }
    }
    cJSON_AddItemToObject(payload, "parameters", params);
    cJSON_AddItemToObject(root, "payload", payload);

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) {
        return false;
    }
    int sent = esp_websocket_client_send_text(s_voice.ws, json, (int)strlen(json), pdMS_TO_TICKS(100));
    cJSON_free(json);
    if (sent <= 0) {
        ESP_LOGE(TAG, "ASR run-task send failed");
        s_voice.asr_failed = true;
        return false;
    }
    s_voice.ws_run_sent = true;
    return true;
}

static bool asr_stream_send_finish(void)
{
    if (!s_voice.ws || !s_voice.ws_run_sent) {
        return false;
    }
    cJSON *root = cJSON_CreateObject();
    cJSON *header = cJSON_CreateObject();
    cJSON *payload = cJSON_CreateObject();
    cJSON *input = cJSON_CreateObject();
    if (!root || !header || !payload || !input) {
        cJSON_Delete(root);
        cJSON_Delete(header);
        cJSON_Delete(payload);
        cJSON_Delete(input);
        return false;
    }
    cJSON_AddStringToObject(header, "action", "finish-task");
    cJSON_AddStringToObject(header, "task_id", s_asr_task_id);
    cJSON_AddStringToObject(header, "streaming", "duplex");
    cJSON_AddItemToObject(root, "header", header);
    cJSON_AddItemToObject(payload, "input", input);
    cJSON_AddItemToObject(root, "payload", payload);

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) {
        return false;
    }
    int sent = esp_websocket_client_send_text(s_voice.ws, json, (int)strlen(json), pdMS_TO_TICKS(100));
    cJSON_free(json);
    return sent > 0;
}

/* Send at most a few 20 ms frames per poll so the capture ring never stalls. */
static bool asr_stream_pump(void)
{
    if (!s_voice.ws || !s_voice.asr_stream_ready || s_voice.asr_failed) {
        return false;
    }
    for (int i = 0; i < 4 && s_voice.asr_sent < s_voice.rec_bytes; i++) {
        size_t remain = s_voice.rec_bytes - s_voice.asr_sent;
        int chunk = remain > READ_CHUNK_BYTES ? READ_CHUNK_BYTES : (int)remain;
        int sent = esp_websocket_client_send_bin(s_voice.ws,
                                                 (const char *)s_voice.pcm + s_voice.asr_sent,
                                                 chunk, pdMS_TO_TICKS(20));
        if (sent <= 0) {
            s_voice.asr_failed = true;
            return false;
        }
        s_voice.asr_sent += (size_t)sent;
    }
    return true;
}

/* Called once the capture is closed; returns true only when the final event
 * arrived and every captured frame was sent. */
static bool asr_stream_finish_wait(void)
{
    if (!s_voice.ws) {
        return false;
    }

    for (int i = 0; i < 100 && !s_voice.asr_stream_ready && !s_voice.asr_failed; i++) {
        if (s_voice.ws_connected && !s_voice.ws_run_sent) {
            asr_stream_send_run();
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (!s_voice.asr_stream_ready || s_voice.asr_failed) {
        return false;
    }

    for (int i = 0; i < 100 && s_voice.asr_sent < s_voice.rec_bytes && !s_voice.asr_failed; i++) {
        asr_stream_pump();
        asr_publish_draft();
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (s_voice.asr_sent < s_voice.rec_bytes || s_voice.asr_failed) {
        return false;
    }

    /* The server can end the task by VAD before we send finish-task. */
    if (s_voice.asr_finished) {
        return true;
    }
    if (!asr_stream_send_finish()) {
        return false;
    }

    for (int i = 0; i < 150 && !s_voice.asr_finished && !s_voice.asr_failed; i++) {
        asr_publish_draft();
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return s_voice.asr_finished && !s_voice.asr_failed;
}

/* ------------------------------------------------------------------ TTS */

static void sanitize_for_tts(const char *in, char *out, size_t out_size)
{
    size_t o = 0;
    size_t chars = 0;
    for (size_t i = 0; in[i] && o + 1 < out_size; i++) {
        char c = in[i];
        if (c == '*' || c == '`' || c == '#' || c == '_' || c == '>' || c == '|') {
            continue;
        }
        if (chars >= TTS_MAX_CHARS && (((unsigned char)c & 0xC0) != 0x80)) {
            break;
        }
        out[o++] = c;
        if (((unsigned char)c & 0xC0) != 0x80) {
            chars++;
        }
    }
    out[o] = '\0';
}

/* The UI font is a CJK subset without emoji glyphs. Keep the text valid for
 * the bubble by dropping pictographic code points instead of showing tofu. */
static size_t utf8_decode(const char *s, uint32_t *cp)
{
    unsigned char b0 = (unsigned char)s[0];
    if (b0 < 0x80) {
        *cp = b0;
        return 1;
    }
    if ((b0 & 0xE0) == 0xC0 && s[1]) {
        *cp = ((uint32_t)(b0 & 0x1F) << 6) | ((unsigned char)s[1] & 0x3F);
        return 2;
    }
    if ((b0 & 0xF0) == 0xE0 && s[1] && s[2]) {
        *cp = ((uint32_t)(b0 & 0x0F) << 12) |
              ((uint32_t)((unsigned char)s[1] & 0x3F) << 6) |
              ((unsigned char)s[2] & 0x3F);
        return 3;
    }
    if ((b0 & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) {
        *cp = ((uint32_t)(b0 & 0x07) << 18) |
              ((uint32_t)((unsigned char)s[1] & 0x3F) << 12) |
              ((uint32_t)((unsigned char)s[2] & 0x3F) << 6) |
              ((unsigned char)s[3] & 0x3F);
        return 4;
    }
    *cp = 0;
    return 0;
}

static bool utf8_is_unsupported_glyph(uint32_t cp)
{
    return (cp >= 0x1F000 && cp <= 0x1FAFF) || /* emoji, flags, skin tones */
           (cp >= 0x2600 && cp <= 0x27BF) ||   /* misc symbols and dingbats */
           (cp >= 0xFE00 && cp <= 0xFE0F) ||   /* variation selectors */
           (cp >= 0x1F1E6 && cp <= 0x1F1FF) || /* regional indicators */
           cp == 0x200D || cp == 0x20E3;       /* ZWJ, keycap */
}

static void sanitize_for_display(const char *in, char *out, size_t out_size)
{
    size_t o = 0;
    for (size_t i = 0; in[i];) {
        uint32_t cp = 0;
        size_t n = utf8_decode(in + i, &cp);
        if (n == 0) {
            if (o + 1 < out_size) {
                out[o++] = in[i++];
            } else {
                break;
            }
            continue;
        }
        if (!utf8_is_unsupported_glyph(cp)) {
            if (o + n >= out_size) {
                break;
            }
            memcpy(out + o, in + i, n);
            o += n;
        }
        i += n;
    }
    out[o] = '\0';
}


/* ------------------------------------------------------------------ TTS stream */
/* Whole-WAV playback is the stable path after mixer pacing was added. Set to
 * 1 only when re-testing the SSE path. */
#define VOICE_CHAT_TTS_STREAM 0
#define TTS_SSE_BUFFER_MAX (96 * 1024)

static size_t tts_mixer_write_all(const uint8_t *data, size_t len)
{
    size_t total = 0;
    TickType_t last_progress = xTaskGetTickCount();

    while (total < len && !s_voice.interrupt) {
        size_t chunk = len - total;
        if (chunk > 4096) {
            chunk = 4096;
        }
        size_t written = audio_mixer_track_write(s_voice.track, data + total, chunk);
        if (written == 0) {
            if (pdTICKS_TO_MS(xTaskGetTickCount() - last_progress) >= 10000) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        total += written;
        last_progress = xTaskGetTickCount();
    }
    return total;
}

/* Hold the first 800 ms of synthesized speech before touching the mixer. The
 * mixer is a real-time consumer; without this cushion every network jitter
 * becomes a zero-filled gap and the reply sounds stuttering. */
#define TTS_STREAM_PREBUFFER_MS 800
#define TTS_STREAM_PREBUFFER_BYTES \
    ((SAMPLE_RATE * CHANNELS * (BITS_PER_SAMPLE / 8) * TTS_STREAM_PREBUFFER_MS) / 1000)
#define TTS_STREAM_PREBUFFER_CAP (TTS_STREAM_PREBUFFER_BYTES * 2)

typedef struct {
    uint8_t *buf;
    size_t len;
    size_t cap;
    bool started;
} tts_stream_prebuffer_t;

static size_t tts_prebuffer_emit(tts_stream_prebuffer_t *pb)
{
    if (!pb || !pb->buf || pb->len == 0) {
        return 0;
    }
    size_t written = tts_mixer_write_all(pb->buf, pb->len);
    if (written == pb->len) {
        pb->len = 0;
    } else if (written > 0) {
        memmove(pb->buf, pb->buf + written, pb->len - written);
        pb->len -= written;
    }
    return written;
}

static bool tts_prebuffer_push(tts_stream_prebuffer_t *pb, const uint8_t *data,
                               size_t len, size_t *written_out)
{
    *written_out = 0;
    if (!pb || !pb->buf || len == 0) {
        return false;
    }
    if (pb->started) {
        *written_out = tts_mixer_write_all(data, len);
        return *written_out == len;
    }

    if (len > pb->cap - pb->len) {
        *written_out += tts_prebuffer_emit(pb);
        if (pb->len > 0) {
            return false;
        }
        pb->started = true;
        size_t direct = tts_mixer_write_all(data, len);
        *written_out += direct;
        return direct == len;
    }

    memcpy(pb->buf + pb->len, data, len);
    pb->len += len;
    if (pb->len < TTS_STREAM_PREBUFFER_BYTES) {
        return true;
    }

    *written_out += tts_prebuffer_emit(pb);
    if (pb->len > 0) {
        return false;
    }
    pb->started = true;
    return true;
}

static bool tts_prebuffer_flush(tts_stream_prebuffer_t *pb, size_t *written_out)
{
    *written_out = 0;
    if (!pb || !pb->buf || pb->len == 0) {
        return true;
    }
    *written_out = tts_prebuffer_emit(pb);
    return pb->len == 0;
}

static int tts_sse_handle_event(const char *event, tts_stream_prebuffer_t *pb,
                                size_t *audio_bytes, bool *finished)
{
    cJSON *root = cJSON_Parse(event);
    if (!root) {
        return 0;
    }

    const cJSON *output = cJSON_GetObjectItemCaseSensitive(root, "output");
    const cJSON *finish = output ? cJSON_GetObjectItemCaseSensitive(output, "finish_reason") : NULL;
    const cJSON *audio = output ? cJSON_GetObjectItemCaseSensitive(output, "audio") : NULL;
    const cJSON *data = audio ? cJSON_GetObjectItemCaseSensitive(audio, "data") : NULL;

    int rc = 0;
    if (cJSON_IsString(data) && data->valuestring && data->valuestring[0]) {
        size_t src_len = strlen(data->valuestring);
        size_t cap = src_len * 3 / 4 + 8;
        uint8_t *raw = ps_malloc(cap);
        size_t out_len = 0;
        if (!raw) {
            cJSON_Delete(root);
            return -1;
        }
        if (mbedtls_base64_decode(raw, cap, &out_len, (const uint8_t *)data->valuestring, src_len) != 0) {
            free(raw);
            cJSON_Delete(root);
            return -1;
        }
        if (out_len & 1) {
            out_len--;
        }
        if (out_len > 0) {
            size_t written = 0;
            bool ok = tts_prebuffer_push(pb, raw, out_len, &written);
            *audio_bytes += written;
            if (!ok) {
                rc = s_voice.interrupt ? 1 : -1;
            }
        }
        free(raw);
    }

    if (cJSON_IsString(finish) && finish->valuestring && strcmp(finish->valuestring, "stop") == 0) {
        *finished = true;
    }

    cJSON_Delete(root);
    return rc;
}

/* Stream PCM chunks from DashScope SSE into the mixer. This starts audio as
 * soon as the first synthesized chunk arrives instead of waiting for the whole
 * reply to finish downloading. Returns 1 if audio was produced, 0 if the
 * service returned no audio (caller may fall back), -1 on a hard failure. */
static int tts_stream_play(const app_config_t *cfg, const char *text)
{
    char clean[TTS_MAX_BYTES + 1];
    sanitize_for_tts(text, clean, sizeof(clean));
    if (!clean[0]) {
        return 0;
    }

    cJSON *root = cJSON_CreateObject();
    cJSON *input = cJSON_CreateObject();
    if (!root || !input) {
        cJSON_Delete(root);
        cJSON_Delete(input);
        return -1;
    }
    cJSON_AddStringToObject(root, "model", cfg->tts_model[0] ? cfg->tts_model : "qwen-audio-3.1-tts-flash");
    cJSON_AddStringToObject(input, "text", clean);
    if (cfg->tts_voice[0]) {
        cJSON_AddStringToObject(input, "voice", cfg->tts_voice);
    }
    /* Raw 16-bit PCM avoids WAV headers and decoder dependencies. */
    cJSON_AddStringToObject(input, "format", "pcm");
    cJSON_AddNumberToObject(input, "sample_rate", SAMPLE_RATE);
    cJSON_AddItemToObject(root, "input", input);
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!body) {
        return -1;
    }

    char url[384];
    snprintf(url, sizeof(url), "%s/api/v1/services/audio/tts/SpeechSynthesizer",
             cfg->tts_base_url[0] ? cfg->tts_base_url : "https://dashscope.aliyuncs.com");

    char auth[APP_CONFIG_STR_LEN + 8];
    snprintf(auth, sizeof(auth), "Bearer %s", cfg->tts_api_key);

    esp_http_client_config_t http_cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .buffer_size = 8192,
        .buffer_size_tx = 8192,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    if (!client) {
        cJSON_free(body);
        return -1;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Authorization", auth);
    esp_http_client_set_header(client, "Accept", "text/event-stream");
    esp_http_client_set_header(client, "X-DashScope-SSE", "enable");

    esp_err_t err = esp_http_client_open(client, (int)strlen(body));
    if (err == ESP_OK) {
        size_t sent = 0;
        while (sent < strlen(body)) {
            int w = esp_http_client_write(client, body + sent, (int)(strlen(body) - sent));
            if (w <= 0) {
                err = ESP_FAIL;
                break;
            }
            sent += (size_t)w;
        }
    }
    cJSON_free(body);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "TTS stream open failed: %s", esp_err_to_name(err));
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return -1;
    }

    int content_len = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        char err_body[257] = {0};
        esp_http_client_read(client, err_body, sizeof(err_body) - 1);
        ESP_LOGE(TAG, "TTS stream HTTP %d: %.200s", status, err_body);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return -1;
    }
    (void)content_len;

    char *line = ps_malloc(TTS_SSE_BUFFER_MAX);
    char *event = ps_malloc(TTS_SSE_BUFFER_MAX);
    if (!line || !event) {
        free(line);
        free(event);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return -1;
    }

    tts_stream_prebuffer_t pb = {
        .buf = ps_malloc(TTS_STREAM_PREBUFFER_CAP),
        .cap = TTS_STREAM_PREBUFFER_CAP,
    };
    if (!pb.buf) {
        ESP_LOGW(TAG, "TTS prebuffer allocation failed, falling back to whole WAV");
        free(line);
        free(event);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return 0;
    }

    size_t line_len = 0;
    size_t event_len = 0;
    size_t audio_bytes = 0;
    bool finished = false;
    int result = 0;
    uint8_t tmp[4096];

    for (;;) {
        if (s_voice.interrupt) {
            result = 1;
            goto stream_done;
        }
        int n = esp_http_client_read(client, (char *)tmp, sizeof(tmp));
        if (n == 0) {
            break;
        }
        if (n < 0) {
            ESP_LOGW(TAG, "TTS stream read failed");
            result = audio_bytes ? 1 : -1;
            break;
        }

        for (int i = 0; i < n; i++) {
            char c = (char)tmp[i];
            if (c == '\n') {
                if (line_len > 0 && line[line_len - 1] == '\r') {
                    line_len--;
                }
                line[line_len] = '\0';
                if (line_len == 0) {
                    if (event_len > 0) {
                        event[event_len] = '\0';
                        int rc = tts_sse_handle_event(event, &pb, &audio_bytes, &finished);
                        event_len = 0;
                        if (rc != 0) {
                            result = audio_bytes ? 1 : -1;
                            goto stream_done;
                        }
                        if (finished) {
                            goto stream_done;
                        }
                    }
                } else if (strncmp(line, "data:", 5) == 0) {
                    const char *payload = line + 5;
                    while (*payload == ' ') {
                        payload++;
                    }
                    size_t payload_len = strlen(payload);
                    if (event_len + payload_len + 1 >= TTS_SSE_BUFFER_MAX) {
                        ESP_LOGW(TAG, "TTS SSE event too large");
                        result = audio_bytes ? 1 : -1;
                        goto stream_done;
                    }
                    memcpy(event + event_len, payload, payload_len);
                    event_len += payload_len;
                }
                line_len = 0;
            } else if (c != '\r') {
                if (line_len + 1 >= TTS_SSE_BUFFER_MAX) {
                    ESP_LOGW(TAG, "TTS SSE line too large");
                    result = audio_bytes ? 1 : -1;
                    goto stream_done;
                }
                line[line_len++] = c;
            }
        }
    }

    if (event_len > 0) {
        event[event_len] = '\0';
        (void)tts_sse_handle_event(event, &pb, &audio_bytes, &finished);
    }

stream_done:
    if (!s_voice.interrupt) {
        size_t flushed = 0;
        if (!tts_prebuffer_flush(&pb, &flushed)) {
            result = audio_bytes ? 1 : -1;
        }
        audio_bytes += flushed;
    }
    free(pb.buf);
    free(line);
    free(event);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (s_voice.interrupt) {
        stop_playback();
        return 1;
    }
    if (audio_bytes > 0) {
        audio_mixer_track_flush(s_voice.track);
        ESP_LOGI(TAG, "TTS stream done: %u bytes", (unsigned)audio_bytes);
        return result < 0 ? 1 : 1;
    }
    return result;
}

static esp_err_t synthesize_one(const app_config_t *cfg, const char *text, int index,
                                char *path, size_t path_size)
{
    char clean[TTS_MAX_BYTES + 1];
    sanitize_for_tts(text, clean, sizeof(clean));
    if (!clean[0]) {
        return ESP_ERR_INVALID_ARG;
    }

    cJSON *root = cJSON_CreateObject();
    cJSON *input = cJSON_CreateObject();
    if (!root || !input) {
        cJSON_Delete(root);
        cJSON_Delete(input);
        return ESP_ERR_NO_MEM;
    }
    /* play_wav_direct is the only reliable local playback path on this board;
     * force WAV instead of inheriting the legacy mp3 default. */
    const char *fmt = "wav";
    cJSON_AddStringToObject(root, "model", cfg->tts_model[0] ? cfg->tts_model : "qwen-audio-3.1-tts-flash");
    cJSON_AddStringToObject(input, "text", clean);
    if (cfg->tts_voice[0]) {
        cJSON_AddStringToObject(input, "voice", cfg->tts_voice);
    }
    cJSON_AddStringToObject(input, "format", fmt);
    /* The mixer/player run at 16 kHz mono; ask TTS for the same rate. */
    cJSON_AddNumberToObject(input, "sample_rate", SAMPLE_RATE);
    cJSON_AddItemToObject(root, "input", input);
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!body) {
        return ESP_ERR_NO_MEM;
    }

    char url[384];
    snprintf(url, sizeof(url), "%s/api/v1/services/audio/tts/SpeechSynthesizer",
             cfg->tts_base_url[0] ? cfg->tts_base_url : "https://dashscope.aliyuncs.com");
    char auth[APP_CONFIG_STR_LEN + 8];
    snprintf(auth, sizeof(auth), "Bearer %s", cfg->tts_api_key);

    buf_t resp = {0};
    int status = 0;
    TickType_t t0 = xTaskGetTickCount();
    esp_err_t err = http_post(url, auth, "application/json", (const uint8_t *)body, strlen(body), TTS_HTTP_TIMEOUT_MS, &resp, &status);
    unsigned elapsed_ms = (unsigned)pdTICKS_TO_MS(xTaskGetTickCount() - t0);
    cJSON_free(body);
    ESP_LOGI(TAG, "TTS HTTP done: status=%d body=%u elapsed=%u ms",
             status, (unsigned)resp.len, elapsed_ms);
    if (s_voice.interrupt) {
        free(resp.data);
        return ESP_ERR_INVALID_STATE;
    }
    if (err != ESP_OK) {
        free(resp.data);
        return err;
    }
    if (status != 200 || !resp.data) {
        ESP_LOGE(TAG, "TTS HTTP %d: %.120s", status, resp.data ? resp.data : "");
        free(resp.data);
        return ESP_FAIL;
    }

    cJSON *r = cJSON_Parse(resp.data);
    free(resp.data);
    if (!r) {
        return ESP_FAIL;
    }
    const cJSON *output = cJSON_GetObjectItemCaseSensitive(r, "output");
    const cJSON *audio = output ? cJSON_GetObjectItemCaseSensitive(output, "audio") : NULL;
    const cJSON *data = audio ? cJSON_GetObjectItemCaseSensitive(audio, "data") : NULL;
    const cJSON *url_item = audio ? cJSON_GetObjectItemCaseSensitive(audio, "url") : NULL;

    char name[48];
    snprintf(name, sizeof(name), "voice_reply_%d.%s", index, fmt);

    esp_err_t result = ESP_FAIL;
    if (cJSON_IsString(data) && data->valuestring && data->valuestring[0]) {
        size_t src_len = strlen(data->valuestring);
        size_t cap = src_len * 3 / 4 + 4;
        uint8_t *raw = ps_malloc(cap);
        size_t out_len = 0;
        if (raw && mbedtls_base64_decode(raw, cap, &out_len, (const uint8_t *)data->valuestring, src_len) == 0) {
            if (strcmp(fmt, "wav") == 0) {
                if (!wav_prepare_16k(&raw, &out_len)) {
                    wav_fix_streaming_header(raw, out_len);
                }
            }
            claw_paths_join(CLAW_PATH_DATA, name, path, path_size);
            FILE *f = fopen(path, "wb");
            if (f) {
                fwrite(raw, 1, out_len, f);
                fclose(f);
                result = ESP_OK;
                ESP_LOGI(TAG, "TTS audio %u bytes -> %s", (unsigned)out_len, path);
            }
        }
        free(raw);
    } else if (cJSON_IsString(url_item) && url_item->valuestring && url_item->valuestring[0]) {
        buf_t dl = {0};
        int st = 0;
        if (http_get(url_item->valuestring, TTS_HTTP_TIMEOUT_MS, &dl, &st) == ESP_OK && st == 200 && dl.data) {
            if (strcmp(fmt, "wav") == 0) {
                uint8_t *audio = (uint8_t *)dl.data;
                size_t audio_len = dl.len;
                if (wav_prepare_16k(&audio, &audio_len)) {
                    dl.data = (char *)audio;
                    dl.len = audio_len;
                } else {
                    wav_fix_streaming_header((uint8_t *)dl.data, dl.len);
                }
            }
            claw_paths_join(CLAW_PATH_DATA, name, path, path_size);
            FILE *f = fopen(path, "wb");
            if (f) {
                fwrite(dl.data, 1, dl.len, f);
                fclose(f);
                result = ESP_OK;
                ESP_LOGI(TAG, "TTS downloaded %u bytes -> %s", (unsigned)dl.len, path);
            }
        }
        free(dl.data);
    } else {
        ESP_LOGE(TAG, "TTS response has neither data nor url");
    }
    cJSON_Delete(r);
    return result;
}

/* ------------------------------------------------------------------ playback */

static esp_err_t mix_write_cb(const void *data, size_t bytes, void *user_ctx)
{
    (void)user_ctx;
    if (!s_voice.track) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t written = audio_mixer_track_write(s_voice.track, data, bytes);
    return written == bytes ? ESP_OK : ESP_FAIL;
}

static esp_err_t init_audio_output(void)
{
    audio_mixer_handle_t mixer = NULL;
    if (audio_hub_get_mixer(&mixer) != ESP_OK) {
        ESP_LOGE(TAG, "audio mixer not available");
        return ESP_ERR_INVALID_STATE;
    }
    if (audio_mixer_open_track(mixer, AUDIO_MIXER_TRACK_APP, "voice_chat", &s_voice.track) != ESP_OK) {
        ESP_LOGE(TAG, "open APP mixer track failed");
        return ESP_ERR_INVALID_STATE;
    }

    uint32_t rate = SAMPLE_RATE;
    uint8_t channels = CHANNELS, bits = BITS_PER_SAMPLE;
    audio_mixer_track_info(s_voice.track, &rate, &channels, &bits);

    audio_playback_config_t pc = {
        .output_format = {.sample_rate = rate, .channels = channels, .bits = bits},
        .write = mix_write_cb,
        .write_ctx = NULL,
        .event = NULL,
        .event_ctx = NULL,
    };
    return audio_playback_create(&pc, &s_voice.player);
}

static void stop_playback(void)
{
    if (s_voice.player) {
        audio_playback_stop(s_voice.player);
    }
    if (s_voice.track) {
        audio_mixer_track_flush(s_voice.track);
    }
}

/*
 * esp_player in this build has no PCM decoder registered, so WAV files fail
 * in PREPARING. The mixer track already accepts 16 kHz mono s16 PCM; play the
 * WAV data directly and pace it in ~20 ms chunks.
 */
static bool play_wav_direct(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        ESP_LOGE(TAG, "direct wav open failed: %s", path);
        return false;
    }
    long file_size = ftell(f);
    if (file_size <= 0) {
        fseek(f, 0, SEEK_END);
        file_size = ftell(f);
        fseek(f, 0, SEEK_SET);
    }
    if (file_size <= 44 || file_size > 1024 * 1024) {
        fclose(f);
        return false;
    }

    uint8_t *data = ps_malloc((size_t)file_size);
    if (!data) {
        fclose(f);
        return false;
    }
    size_t got = fread(data, 1, (size_t)file_size, f);
    fclose(f);

    wav_info_t info = {0};
    if (got < 44 || !wav_parse(data, got, &info) ||
        info.format != 1 || info.channels != 1 || info.bits != 16 ||
        info.sample_rate != SAMPLE_RATE) {
        ESP_LOGE(TAG, "direct wav unsupported: fmt=%u ch=%u bits=%u rate=%u",
                 (unsigned)info.format, (unsigned)info.channels,
                 (unsigned)info.bits, (unsigned)info.sample_rate);
        free(data);
        return false;
    }

    ESP_LOGI(TAG, "direct wav parsed: off=%u len=%u", (unsigned)info.data_off, (unsigned)info.data_len);
    audio_mixer_track_flush(s_voice.track);
    ESP_LOGI(TAG, "direct wav flush done");
    const uint8_t *pcm = data + info.data_off;
    size_t remaining = info.data_len;
    bool played = true;
    TickType_t last_progress = xTaskGetTickCount();
    while (remaining > 0 && !s_voice.interrupt) {
        size_t chunk = remaining > 640 ? 640 : remaining; /* 20 ms at 16 kHz */
        size_t written = audio_mixer_track_write(s_voice.track, pcm, chunk);
        if (written == 0) {
            /* The 128-frame ring can still run dry under Wi-Fi/UI load.
             * Keep feeding it instead of truncating the sentence. */
            if (pdTICKS_TO_MS(xTaskGetTickCount() - last_progress) >= 10000) {
                played = false;
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        last_progress = xTaskGetTickCount();
        pcm += written;
        remaining -= written;
    }
    audio_mixer_track_status_t st = {0};
    if (audio_mixer_track_get_status(s_voice.track, &st) == ESP_OK) {
        ESP_LOGI(TAG, "direct wav mixer: queued=%u/%u consumed=%llu missing=%llu",
                 (unsigned)st.queued_bytes, (unsigned)st.capacity_bytes,
                 (unsigned long long)st.consumed_frames,
                 (unsigned long long)st.missing_frames);
    }
    ESP_LOGI(TAG, "direct wav done: played=%d remaining=%u interrupt=%d", (int)played, (unsigned)remaining, (int)s_voice.interrupt);
    free(data);
    return played;
}

static void play_and_watch(const char *path)
{
    if (strstr(path, ".wav") != NULL) {
        if (!play_wav_direct(path)) {
            ESP_LOGE(TAG, "direct wav playback failed: %s", path);
        }
        return;
    }

    audio_mixer_track_flush(s_voice.track);
    esp_err_t err = audio_playback_play(s_voice.player, path, 0, false);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "playback failed: %s (%s)", esp_err_to_name(err), path);
        return;
    }

    for (;;) {
        if (s_voice.interrupt) {
            stop_playback();
            return;
        }
        audio_playback_status_t st = {0};
        if (audio_playback_get_status(s_voice.player, &st) != ESP_OK) {
            return;
        }
        if (st.state == AUDIO_PLAYER_FINISHED || st.state == AUDIO_PLAYER_ERROR ||
            st.state == AUDIO_PLAYER_IDLE || st.state == AUDIO_PLAYER_STOPPED) {
            if (st.state == AUDIO_PLAYER_ERROR) {
                ESP_LOGE(TAG, "playback error: %s", esp_err_to_name(st.last_error));
            }
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

/* ------------------------------------------------------------------ agent */

static esp_err_t ask_agent(const char *text, char *reply, size_t reply_size)
{
    claw_core_handle_t core = app_claw_get_core();
    if (!core) {
        return ESP_ERR_INVALID_STATE;
    }

    claw_core_request_t req = {
        .request_id = ++s_voice.request_seq,
        .session_id = "voice",
        .user_text = text,
        .source_channel = "voice",
    };
    claw_core_message_receipt_t receipt = {0};
    esp_err_t err = claw_core_post_message(core, &req, 2000, &receipt);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "post message failed: %s", esp_err_to_name(err));
        return err;
    }

    claw_core_response_t resp = {0};
    err = claw_core_receive_for(core, receipt.run_id, &resp, AGENT_TIMEOUT_MS);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "agent response timeout/failed: %s", esp_err_to_name(err));
        return err;
    }

    bool ok = resp.status == CLAW_CORE_RESPONSE_STATUS_OK && resp.text && resp.text[0];
    if (ok) {
        snprintf(reply, reply_size, "%s", resp.text);
    } else if (resp.error_message) {
        ESP_LOGE(TAG, "agent error: %s", resp.error_message);
    }
    claw_core_response_free(&resp);
    return ok ? ESP_OK : ESP_FAIL;
}

static const char *next_sentence(const char *p, char *out, size_t out_size)
{
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    if (!*p) {
        return NULL;
    }
    size_t o = 0;
    while (*p && o + 4 < out_size && o < TTS_SENTENCE_MAX) {
        unsigned char c = (unsigned char)*p++;
        out[o++] = (char)c;
        if (c == '\n' || c == '\r') {
            break;
        }
        if ((c == '.' || c == '?' || c == '!') && (*p == ' ' || *p == '\0' || *p == '\n')) {
            break;
        }
        /* 。(E3 80 82) only: don't split at 、or ，, because each split becomes
         * another TTS HTTP request and a multi-second gap in playback. */
        if (c == 0xE3 && (unsigned char)p[0] == 0x80 &&
            (unsigned char)p[1] == 0x82) {
            out[o++] = *p++;
            out[o++] = *p++;
            break;
        }
        /* ！(EF BC 81) ？(EF BC 9F); leave ，(EF BC 8C) inside the chunk. */
        if (c == 0xEF && (unsigned char)p[0] == 0xBC) {
            unsigned char t = (unsigned char)p[1];
            if (t == 0x81 || t == 0x9F) {
                out[o++] = *p++;
                out[o++] = *p++;
                break;
            }
        }
    }
    out[o] = '\0';
    return p;
}

static void speak_reply(const app_config_t *cfg, const char *reply)
{
    if (!s_voice.tts_enabled) {
        ESP_LOGI(TAG, "TTS disabled, text reply only");
        return;
    }
    const char *p = reply;
    char sentence[TTS_SENTENCE_MAX + 1];
    char path[128];
    int index = 0;

    /* Synthesize the whole short reply in one request. Per-sentence TTS
     * creates multi-second gaps between sentences on this device. The stream
     * switch is deliberately checked separately: when streaming is disabled
     * (the default), we must still take this whole-WAV path instead of falling
     * through to the sentence loop. */
    if (strlen(reply) <= TTS_MAX_BYTES) {
        ESP_LOGI(TAG, "TTS whole reply: %u bytes", (unsigned)strlen(reply));
        if (VOICE_CHAT_TTS_STREAM) {
            int streamed = tts_stream_play(cfg, reply);
            if (streamed > 0) {
                return;
            }
            if (streamed < 0) {
                ESP_LOGW(TAG, "streaming TTS failed, falling back to WAV");
            }
        }
        esp_err_t err = synthesize_one(cfg, reply, 0, path, sizeof(path));
        if (err == ESP_OK) {
            play_and_watch(path);
        } else {
            ESP_LOGW(TAG, "whole-reply TTS failed: %s", esp_err_to_name(err));
        }
        return;
    }

    while ((p = next_sentence(p, sentence, sizeof(sentence))) != NULL) {
        if (s_voice.interrupt || s_voice.state != VOICE_CHAT_SPEAKING) {
            return;
        }
        if (synthesize_one(cfg, sentence, index % 4, path, sizeof(path)) != ESP_OK) {
            ESP_LOGW(TAG, "sentence TTS failed, skip");
            continue;
        }
        play_and_watch(path);
        index++;
    }
}

/* ------------------------------------------------------------------ turn */

static esp_err_t start_recording(void)
{
    if (s_voice.state != VOICE_CHAT_IDLE && s_voice.state != VOICE_CHAT_ERROR) {
        return ESP_ERR_INVALID_STATE;
    }
    audio_capture_handle_t capture = NULL;
    if (audio_hub_get_capture(&capture) != ESP_OK) {
        ESP_LOGE(TAG, "audio capture not available");
        return ESP_ERR_INVALID_STATE;
    }
    audio_capture_sub_format_t fmt = {0};
    if (audio_capture_open_subscriber(capture, AUDIO_CAPTURE_SUB_APP, &fmt, "voice_chat",
                                      &s_voice.sub) != ESP_OK) {
        ESP_LOGE(TAG, "capture subscriber busy");
        return ESP_FAIL;
    }
    audio_capture_sub_flush(s_voice.sub);
    s_voice.rec_bytes = 0;
    s_voice.rec_start = xTaskGetTickCount();
    s_voice.interrupt = false;
    s_vad_speech_frames = 0;
    s_vad_silence_frames = 0;

    /* Open the DashScope realtime ASR before the first frames arrive. Audio
     * captured while the socket is still handshaking stays in s_voice.pcm and
     * is replayed once task-started lands. */
    app_config_t *cfg = calloc(1, sizeof(*cfg));
    if (cfg && app_config_load(cfg) == ESP_OK && asr_stream_available(cfg)) {
        (void)asr_stream_begin(cfg);
    } else {
        asr_stream_stop();
    }
    free(cfg);

    set_state(VOICE_CHAT_LISTENING, "recording");
    return ESP_OK;
}

static int frame_rms(const uint8_t *pcm, size_t bytes)
{
    const int16_t *s = (const int16_t *)pcm;
    size_t samples = bytes / sizeof(int16_t);
    if (!samples) {
        return 0;
    }
    int64_t acc = 0;
    for (size_t i = 0; i < samples; i++) {
        acc += (int64_t)s[i] * s[i];
    }
    return (int)(sqrtf((float)acc / (float)samples));
}

static void poll_recording(void)
{
    if (!s_voice.sub) {
        return;
    }

    if (s_voice.ws && s_voice.ws_connected && !s_voice.ws_run_sent) {
        asr_stream_send_run();
    }
    asr_publish_draft();

    size_t n = audio_capture_sub_read(s_voice.sub, s_voice.pcm + s_voice.rec_bytes,
                                      READ_CHUNK_BYTES, 20);
    if (n == 0) {
        return;
    }
    int rms = frame_rms(s_voice.pcm + s_voice.rec_bytes, n);
    s_voice.rec_bytes += n;
    asr_stream_pump();

    static TickType_t last_log;
    if (rms >= VAD_RMS_THRESHOLD) {
        s_vad_speech_frames++;
        s_vad_silence_frames = 0;
    } else if (s_vad_speech_frames >= VAD_MIN_SPEECH_FRAMES) {
        s_vad_silence_frames++;
    }
    TickType_t now = xTaskGetTickCount();
    if (now - last_log > pdMS_TO_TICKS(1000)) {
        last_log = now;
        ESP_LOGD(TAG, "rms=%d speech=%d silence=%d bytes=%u", rms, s_vad_speech_frames,
                 s_vad_silence_frames, (unsigned)s_voice.rec_bytes);
    }

    bool vad_end = !s_voice.ptt_active &&
                   s_vad_speech_frames >= VAD_MIN_SPEECH_FRAMES &&
                   s_vad_silence_frames >= VAD_SILENCE_FRAMES;
    bool timeout = s_voice.rec_bytes >= MAX_PCM_BYTES ||
                   (now - s_voice.rec_start) >= pdMS_TO_TICKS(MAX_RECORD_SECONDS * 1000);
    if (vad_end || timeout) {
        ESP_LOGI(TAG, "auto stop (%s)", vad_end ? "vad" : "timeout");
        (void)voice_cmd_send(VOICE_CMD_END);
    }
}

static void finish_and_process(void)
{
    s_voice.ptt_active = false;
    if (s_voice.sub) {
        audio_capture_close_subscriber(s_voice.sub);
        s_voice.sub = NULL;
    }
    size_t total = s_voice.rec_bytes;
    if (total < MIN_RECORD_BYTES) {
        ESP_LOGW(TAG, "record too short (%u bytes), ignored", (unsigned)total);
        asr_stream_stop();
        asr_emit_text("", false);
        set_state(VOICE_CHAT_IDLE, "short");
        return;
    }
    ESP_LOGI(TAG, "recorded %u bytes (%.1f s)", (unsigned)total, (double)total / (SAMPLE_RATE * 2));

    /* app_config_t is ~7 KB; keep it off the voice task stack. */
    app_config_t *cfg = calloc(1, sizeof(*cfg));
    if (cfg == NULL) {
        ESP_LOGE(TAG, "config alloc failed");
        asr_stream_stop();
        asr_emit_text("", false);
        set_state(VOICE_CHAT_ERROR, "config");
        return;
    }
    if (app_config_load(cfg) != ESP_OK) {
        ESP_LOGE(TAG, "load config failed");
        asr_stream_stop();
        asr_emit_text("", false);
        free(cfg);
        set_state(VOICE_CHAT_ERROR, "config");
        return;
    }
    if (atoi(cfg->asr_enabled) == 0 || (!cfg->asr_api_key[0] && !s_voice.ws)) {
        ESP_LOGE(TAG, "ASR not configured");
        asr_stream_stop();
        asr_emit_text("", false);
        free(cfg);
        set_state(VOICE_CHAT_ERROR, "no asr key");
        return;
    }
    if (atoi(cfg->tts_enabled) == 0 || !cfg->tts_api_key[0]) {
        ESP_LOGE(TAG, "TTS not configured");
        asr_stream_stop();
        asr_emit_text("", false);
        free(cfg);
        set_state(VOICE_CHAT_ERROR, "no tts key");
        return;
    }
    if (!cfg->llm_api_key[0]) {
        ESP_LOGE(TAG, "LLM key missing");
        asr_stream_stop();
        asr_emit_text("", false);
        free(cfg);
        set_state(VOICE_CHAT_ERROR, "no llm key");
        return;
    }

    set_state(VOICE_CHAT_THINKING, "asr");
    char text[TTS_MAX_CHARS * 2] = {0};

    /* Preferred path: the WebSocket stream already has the whole utterance.
     * If it did not finish (network/key/model error), fall back to the
     * configured file-transcription endpoint using the same captured PCM. */
    if (asr_stream_finish_wait()) {
        asr_get_final(text, sizeof(text));
    }
    asr_stream_stop();

    if (!text[0]) {
        if (!cfg->asr_api_key[0] ||
            transcribe(cfg, s_voice.pcm, total, text, sizeof(text)) != ESP_OK) {
            ESP_LOGE(TAG, "ASR failed");
            asr_emit_text("", false);
            free(cfg);
            set_state(VOICE_CHAT_ERROR, "asr failed");
            return;
        }
    }
    ESP_LOGI(TAG, "ASR >> %s", text);
    asr_emit_text(text, true);

    char reply[TTS_MAX_CHARS * 3];
    if (ask_agent(text, reply, sizeof(reply)) != ESP_OK) {
        free(cfg);
        set_state(VOICE_CHAT_ERROR, "agent failed");
        return;
    }
    ESP_LOGI(TAG, "LLM >> %s", reply);
    notify_text(VOICE_CHAT_ROLE_ASSISTANT, reply);

    if (!s_voice.tts_enabled) {
        set_state(VOICE_CHAT_IDLE, "text only");
        free(cfg);
        return;
    }
    s_voice.interrupt = false;
    set_state(VOICE_CHAT_SPEAKING, "tts");
    speak_reply(cfg, reply);
    stop_playback();
    set_state(VOICE_CHAT_IDLE, s_voice.interrupt ? "interrupted" : "done");
    free(cfg);
}

/* ------------------------------------------------------------------ tasks */

#if VOICE_CHAT_PTT_ENABLED
static void button_task(void *arg)
{
    (void)arg;
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PTT_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);

    int prev = 1;
    int stable = 0;
    while (s_voice.running) {
        int level = gpio_get_level(PTT_GPIO);
        if (level != prev) {
            stable = 0;
            prev = level;
        } else if (stable < BUTTON_DEBOUNCE_MS / 20 + 1) {
            stable++;
        }
        if (stable == BUTTON_DEBOUNCE_MS / 20 + 1) {
            if (level == 0) {
                if (s_voice.state == VOICE_CHAT_SPEAKING) {
                    s_voice.interrupt = true;
                } else {
                    voice_cmd_t cmd = VOICE_CMD_BEGIN;
                    xQueueSend(s_voice.cmd_q, &cmd, 0);
                }
            } else {
                voice_cmd_t cmd = VOICE_CMD_END;
                xQueueSend(s_voice.cmd_q, &cmd, 0);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    vTaskDelete(NULL);
}
#endif

static void voice_task(void *arg)
{
    (void)arg;
    voice_cmd_t cmd;
    while (s_voice.running) {
        if (xQueueReceive(s_voice.cmd_q, &cmd, pdMS_TO_TICKS(20)) == pdTRUE) {
            switch (cmd) {
            case VOICE_CMD_BEGIN: {
                esp_err_t begin_err = start_recording();
                if (begin_err != ESP_OK) {
                    ESP_LOGW(TAG, "start recording failed: %s (state=%s)",
                             esp_err_to_name(begin_err),
                             voice_chat_state_name(s_voice.state));
                    s_voice.ptt_active = false;
                }
                break;
            }
            case VOICE_CMD_END:
                if (s_voice.state == VOICE_CHAT_LISTENING) {
                    finish_and_process();
                }
                break;
            case VOICE_CMD_INTERRUPT:
                s_voice.interrupt = true;
                stop_playback();
                break;
            default:
                break;
            }
        }
        if (s_voice.state == VOICE_CHAT_LISTENING) {
            poll_recording();
        }
    }
    if (s_voice.sub) {
        audio_capture_close_subscriber(s_voice.sub);
        s_voice.sub = NULL;
    }
    if (s_voice.caps_stack) {
        vTaskDeleteWithCaps(NULL);
    } else {
        vTaskDelete(NULL);
    }
}

/* ------------------------------------------------------------------ capability */

static esp_err_t voice_cap_execute(const char *input_json,
                                   const claw_cap_call_context_t *ctx,
                                   char *output, size_t output_size)
{
    (void)ctx;
    cJSON *root = input_json && input_json[0] ? cJSON_Parse(input_json) : NULL;
    const cJSON *ja = root ? cJSON_GetObjectItemCaseSensitive(root, "action") : NULL;
    const char *action = cJSON_IsString(ja) ? ja->valuestring : "status";
    esp_err_t err = ESP_OK;

    if (strcmp(action, "begin") == 0) {
        err = voice_chat_begin();
    } else if (strcmp(action, "end") == 0) {
        err = voice_chat_end();
    } else if (strcmp(action, "interrupt") == 0) {
        voice_chat_interrupt();
    } else if (strcmp(action, "status") == 0) {
        /* read-only */
    } else if (strcmp(action, "text") == 0 && ctx != NULL &&
               ctx->caller == CLAW_CAP_CALLER_CONSOLE) {
        const cJSON *jt = cJSON_GetObjectItemCaseSensitive(root, "text");
        err = cJSON_IsString(jt) ? voice_chat_submit_text(jt->valuestring) : ESP_ERR_INVALID_ARG;
    } else {
        err = ESP_ERR_INVALID_ARG;
    }
    cJSON_Delete(root);

    snprintf(output, output_size,
             "{\"state\":\"%s\",\"ok\":%s}",
             voice_chat_state_name(voice_chat_get_state()),
             err == ESP_OK ? "true" : "false");
    return err;
}

static const claw_cap_descriptor_t s_voice_caps[] = {
    {
        .id = "voice_chat",
        .name = "voice_chat",
        .family = "voice",
        .description = "Control the on-device voice loop: begin/end recording, interrupt playback, query state.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = 0,
        .input_schema_json =
            "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\","
            "\"enum\":[\"begin\",\"end\",\"interrupt\",\"status\"]}},\"required\":[\"action\"]}",
        .init = NULL,
        .start = NULL,
        .stop = NULL,
        .execute = voice_cap_execute,
    },
};

static const claw_cap_group_t s_voice_group = {
    .group_id = "voice",
    .plugin_name = "voice_chat",
    .version = "1.0.0",
    .descriptors = s_voice_caps,
    .descriptor_count = sizeof(s_voice_caps) / sizeof(s_voice_caps[0]),
    .plugin_ctx = NULL,
    .group_init = NULL,
    .group_start = NULL,
    .group_stop = NULL,
};

/* ------------------------------------------------------------------ API */

const char *voice_chat_state_name(voice_chat_state_t state)
{
    switch (state) {
    case VOICE_CHAT_IDLE: return "idle";
    case VOICE_CHAT_LISTENING: return "listening";
    case VOICE_CHAT_THINKING: return "thinking";
    case VOICE_CHAT_SPEAKING: return "speaking";
    case VOICE_CHAT_ERROR: return "error";
    default: return "unknown";
    }
}

static void voice_chat_cleanup_start(void)
{
    s_voice.running = false;
    s_voice.state = VOICE_CHAT_IDLE;
    s_voice.task = NULL;
    s_voice.caps_stack = false;
    if (s_voice.player) {
        (void)audio_playback_stop(s_voice.player);
        audio_playback_delete(s_voice.player);
        s_voice.player = NULL;
    }
    if (s_voice.track) {
        (void)audio_mixer_close_track(s_voice.track);
        s_voice.track = NULL;
    }
    if (s_voice.cmd_q) {
        vQueueDelete(s_voice.cmd_q);
        s_voice.cmd_q = NULL;
    }
    free(s_voice.pcm);
    free(s_voice.wav);
    free(s_voice.body);
    s_voice.pcm = NULL;
    s_voice.wav = NULL;
    s_voice.body = NULL;
}

esp_err_t voice_chat_start(void)
{
    if (s_voice.running) {
        return ESP_OK;
    }
    s_voice.pcm = ps_malloc(MAX_PCM_BYTES);
    s_voice.wav = ps_malloc(MAX_PCM_BYTES + 44);
    s_voice.body = ps_malloc(MAX_PCM_BYTES + 1024);
    if (!s_voice.pcm || !s_voice.wav || !s_voice.body) {
        ESP_LOGE(TAG, "PSRAM allocation failed");
        voice_chat_cleanup_start();
        return ESP_ERR_NO_MEM;
    }
    s_voice.cmd_q = xQueueCreate(8, sizeof(voice_cmd_t));
    if (!s_voice.cmd_q) {
        voice_chat_cleanup_start();
        return ESP_ERR_NO_MEM;
    }
    if (init_audio_output() != ESP_OK) {
        ESP_LOGE(TAG, "audio output init failed, voice disabled");
        voice_chat_cleanup_start();
        return ESP_ERR_INVALID_STATE;
    }
    s_voice.state = VOICE_CHAT_IDLE;
    s_voice.running = true;
    s_voice.task = NULL;
    s_voice.caps_stack = true;
    BaseType_t created = xTaskCreateWithCaps(voice_task, "voice_chat", 32768, NULL, 4,
                                             &s_voice.task,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (created != pdPASS) {
        s_voice.caps_stack = false;
        created = xTaskCreate(voice_task, "voice_chat", 24576, NULL, 4, &s_voice.task);
        if (created == pdPASS) {
            ESP_LOGW(TAG, "voice task fell back to internal 24 KB stack");
        }
    }
    if (created != pdPASS) {
        created = xTaskCreate(voice_task, "voice_chat", 16384, NULL, 4, &s_voice.task);
        if (created == pdPASS) {
            ESP_LOGW(TAG, "voice task fell back to internal 16 KB stack");
        }
    }
    if (created != pdPASS) {
        ESP_LOGE(TAG, "voice task create failed: internal largest=%u free=%u psram free=%u",
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        s_voice.running = false;
        voice_chat_cleanup_start();
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "voice task stack: %s", s_voice.caps_stack ? "PSRAM 32 KB" : "internal fallback");
#if VOICE_CHAT_PTT_ENABLED
    xTaskCreate(button_task, "voice_btn", 4096, NULL, 3, NULL);
#endif
    if (!claw_cap_group_exists(s_voice_group.group_id)) {
        esp_err_t cap_err = claw_cap_register_group(&s_voice_group);
        if (cap_err != ESP_OK) {
            ESP_LOGW(TAG, "register voice capability failed: %s", esp_err_to_name(cap_err));
        }
    }
#if VOICE_CHAT_PTT_ENABLED
    ESP_LOGI(TAG, "voice ready: hold GPIO%d (BOOT) to talk", PTT_GPIO);
#else
    ESP_LOGI(TAG, "voice ready: PTT disabled because GPIO0 is shared I2C SDA on this board");
#endif
    return ESP_OK;
}

void voice_chat_stop(void)
{
    s_voice.running = false;
    s_voice.interrupt = true;
    asr_stream_stop();
    stop_playback();
}

voice_chat_state_t voice_chat_get_state(void)
{
    return s_voice.state;
}

bool voice_chat_get_tts_enabled(void)
{
    return s_voice.tts_enabled;
}

void voice_chat_set_tts_enabled(bool enabled)
{
    s_voice.tts_enabled = enabled;
    ESP_LOGI(TAG, "TTS %s", enabled ? "enabled" : "disabled (text only)");
    if (!enabled && s_voice.state == VOICE_CHAT_SPEAKING) {
        voice_chat_interrupt();
    }
}

static bool voice_cmd_send(voice_cmd_t cmd)
{
    if (!s_voice.cmd_q || !s_voice.task) {
        return false;
    }
    if (xQueueSend(s_voice.cmd_q, &cmd, 0) == pdTRUE) {
        return true;
    }

    /* One stalled turn must not wedge the button forever: discard the oldest
     * queued command and keep the newest user intent. */
    voice_cmd_t stale;
    if (xQueueReceive(s_voice.cmd_q, &stale, 0) != pdTRUE) {
        return false;
    }
    return xQueueSend(s_voice.cmd_q, &cmd, 0) == pdTRUE;
}

esp_err_t voice_chat_begin(void)
{
    if (!s_voice.cmd_q || !s_voice.task) {
        return ESP_ERR_INVALID_STATE;
    }
    bool ok = voice_cmd_send(VOICE_CMD_BEGIN);
    if (ok) {
        /* MODE is held: poll_recording must not VAD-end a paused sentence. */
        s_voice.ptt_active = true;
    }
    return ok ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t voice_chat_end(void)
{
    if (!s_voice.cmd_q || !s_voice.task) {
        return ESP_ERR_INVALID_STATE;
    }
    bool ok = voice_cmd_send(VOICE_CMD_END);
    if (ok) {
        s_voice.ptt_active = false;
    }
    return ok ? ESP_OK : ESP_ERR_TIMEOUT;
}

void voice_chat_interrupt(void)
{
    s_voice.interrupt = true;
    if (s_voice.cmd_q) {
        (void)voice_cmd_send(VOICE_CMD_INTERRUPT);
    }
}

typedef struct {
    char text[512];
    bool caps_stack;
} voice_text_job_t;

static void voice_text_task(void *arg)
{
    voice_text_job_t *job = (voice_text_job_t *)arg;

    if (!s_voice.running) {
        set_state(VOICE_CHAT_IDLE, "stopped");
        goto done;
    }
    notify_text(VOICE_CHAT_ROLE_USER, job->text);

    set_state(VOICE_CHAT_THINKING, "text");
    char reply[TTS_MAX_CHARS * 3];
    if (ask_agent(job->text, reply, sizeof(reply)) != ESP_OK) {
        ESP_LOGE(TAG, "text agent failed");
        set_state(VOICE_CHAT_ERROR, "agent failed");
        goto done;
    }
    ESP_LOGI(TAG, "TEXT LLM >> %s", reply);
    notify_text(VOICE_CHAT_ROLE_ASSISTANT, reply);

    /*
     * Typed turns must still work when TTS is disabled. Answer text is
     * already delivered above; speech is an optional enhancement.
     */
    app_config_t *cfg = calloc(1, sizeof(*cfg));
    bool tts = cfg != NULL && s_voice.tts_enabled &&
               app_config_load(cfg) == ESP_OK &&
               atoi(cfg->tts_enabled) != 0 && cfg->tts_api_key[0] != '\0';
    if (tts) {
        s_voice.interrupt = false;
        set_state(VOICE_CHAT_SPEAKING, "tts");
        speak_reply(cfg, reply);
        stop_playback();
    }
    free(cfg);
    set_state(VOICE_CHAT_IDLE, "done");

done:
    s_text_busy = false;
    bool caps_stack = job->caps_stack;
    free(job);
    if (caps_stack) {
        vTaskDeleteWithCaps(NULL);
    } else {
        vTaskDelete(NULL);
    }
}

esp_err_t voice_chat_submit_text(const char *text)
{
    if (!text || !text[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_voice.running || !s_voice.cmd_q) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_text_busy ||
        (s_voice.state != VOICE_CHAT_IDLE && s_voice.state != VOICE_CHAT_ERROR)) {
        ESP_LOGW(TAG, "text rejected: busy=%d state=%d", (int)s_text_busy, (int)s_voice.state);
        return ESP_ERR_INVALID_STATE;
    }

    voice_text_job_t *job = calloc(1, sizeof(*job));
    if (!job) {
        return ESP_ERR_NO_MEM;
    }
    strlcpy(job->text, text, sizeof(job->text));

    s_text_busy = true;

    job->caps_stack = true;
    BaseType_t created = xTaskCreateWithCaps(voice_text_task, "voice_text", 32768, job, 4,
                                             NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (created != pdPASS) {
        job->caps_stack = false;
        created = xTaskCreate(voice_text_task, "voice_text", 16384, job, 4, NULL);
    }
    if (created != pdPASS) {
        ESP_LOGE(TAG, "text task create failed: internal largest=%u free=%u psram free=%u",
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        s_text_busy = false;
        free(job);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
