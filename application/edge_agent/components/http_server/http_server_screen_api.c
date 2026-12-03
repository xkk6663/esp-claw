/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include <stdlib.h>
#include <string.h>

#include "display_service.h"
#include "driver/jpeg_encode.h"
#include "esp_log.h"
#include "freertos/task.h"
#include "lvgl.h"

static const char *TAG = "http_screen";

#define SCREEN_JPEG_DEFAULT_QUALITY 60
#define SCREEN_JPEG_MIN_QUALITY 30
#define SCREEN_JPEG_MAX_QUALITY 90
#define SCREEN_JPEG_ENGINE_TIMEOUT_MS 300
#define SCREEN_JPEG_LOCK_TIMEOUT_MS 2000
/* 4:2:0 chroma blocks need 16-pixel multiples; fall back to 4:4:4 otherwise. */
#define SCREEN_JPEG_SUBSAMPLE_ALIGN 16

static jpeg_encoder_handle_t s_encoder;
static SemaphoreHandle_t s_encoder_lock;
static uint8_t *s_out_buf;
static size_t s_out_buf_size;

static esp_err_t screen_encoder_ensure(void)
{
    if (s_encoder != NULL) {
        return ESP_OK;
    }
    jpeg_encode_engine_cfg_t engine_cfg = {
        .intr_priority = 0,
        .timeout_ms = SCREEN_JPEG_ENGINE_TIMEOUT_MS,
        .flags = { .allow_pd = 0 },
    };
    esp_err_t err = jpeg_new_encoder_engine(&engine_cfg, &s_encoder);
    if (err != ESP_OK) {
        s_encoder = NULL;
        ESP_LOGE(TAG, "create jpeg encoder failed: %s", esp_err_to_name(err));
    }
    return err;
}

static esp_err_t screen_out_buf_reserve(size_t need)
{
    if (s_out_buf != NULL && s_out_buf_size >= need) {
        return ESP_OK;
    }
    jpeg_encode_memory_alloc_cfg_t mem_cfg = { .buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER };
    size_t allocated = 0;
    uint8_t *buffer = jpeg_alloc_encoder_mem(need, &mem_cfg, &allocated);
    if (buffer == NULL) {
        ESP_LOGE(TAG, "allocate jpeg output buffer failed (need=%zu)", need);
        return ESP_ERR_NO_MEM;
    }
    free(s_out_buf);
    s_out_buf = buffer;
    s_out_buf_size = allocated;
    return ESP_OK;
}

static int screen_query_int(httpd_req_t *req, const char *key, int fallback, int min, int max)
{
    char value[16];
    if (http_server_query_get(req, key, value, sizeof(value)) != ESP_OK) {
        return fallback;
    }
    int parsed = atoi(value);
    if (parsed < min) {
        return min;
    }
    if (parsed > max) {
        return max;
    }
    return parsed;
}

static esp_err_t screen_jpeg_handler(httpd_req_t *req)
{
    int quality = screen_query_int(req, "q", SCREEN_JPEG_DEFAULT_QUALITY,
                                   SCREEN_JPEG_MIN_QUALITY, SCREEN_JPEG_MAX_QUALITY);
    int reverse = screen_query_int(req, "swap", 0, 0, 1);

    lv_draw_buf_t *snapshot = NULL;
    /* A display app becomes capturable only after its first present(). A short
     * retry covers the launch window without making normal failures feel slow. */
    for (int attempt = 0; attempt < 3 && snapshot == NULL; ++attempt) {
        if (attempt != 0) {
            vTaskDelay(pdMS_TO_TICKS(150));
        }
        snapshot = display_service_capture_rgb565();
    }
    if (snapshot == NULL) {
        ESP_LOGW(TAG, "no screen frame available (display stopped, no RAW frame presented, or capture busy)");
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "screen capture unavailable");
    }

    uint32_t width = snapshot->header.w;
    uint32_t height = snapshot->header.h;
    esp_err_t err = ESP_OK;

    if (s_encoder_lock == NULL) {
        err = ESP_ERR_INVALID_STATE;
        goto done;
    }
    if (xSemaphoreTake(s_encoder_lock, pdMS_TO_TICKS(SCREEN_JPEG_LOCK_TIMEOUT_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "encoder busy");
        err = ESP_ERR_TIMEOUT;
        goto done;
    }

    err = screen_encoder_ensure();
    if (err != ESP_OK) {
        xSemaphoreGive(s_encoder_lock);
        goto done;
    }
    /* Worst case JPEG can exceed the raw size; keep headroom. */
    err = screen_out_buf_reserve((size_t)width * height * 2 + 8192);
    if (err != ESP_OK) {
        xSemaphoreGive(s_encoder_lock);
        goto done;
    }

    jpeg_encode_cfg_t encode_cfg = {
        /* The header comment swaps these names; the driver and its test app use the
         * conventional meaning, so width is the horizontal count. */
        .width = width,
        .height = height,
        .src_type = JPEG_ENCODE_IN_FORMAT_RGB565,
        .sub_sample = (width % SCREEN_JPEG_SUBSAMPLE_ALIGN == 0 &&
                       height % SCREEN_JPEG_SUBSAMPLE_ALIGN == 0)
                      ? JPEG_DOWN_SAMPLING_YUV420
                      : JPEG_DOWN_SAMPLING_YUV444,
        .image_quality = (uint32_t)quality,
        .pixel_reverse = reverse != 0,
    };
    uint32_t out_size = 0;
    err = jpeg_encoder_process(s_encoder, &encode_cfg, snapshot->data, snapshot->data_size,
                               s_out_buf, s_out_buf_size, &out_size);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "jpeg encode failed: %s", esp_err_to_name(err));
        xSemaphoreGive(s_encoder_lock);
        goto done;
    }

    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t send_err = httpd_resp_send(req, (const char *)s_out_buf, out_size);
    xSemaphoreGive(s_encoder_lock);
    lv_draw_buf_destroy(snapshot);
    if (send_err != ESP_OK) {
        ESP_LOGW(TAG, "send jpeg failed: %s", esp_err_to_name(send_err));
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "frame %ux%u q=%d bytes=%u", (unsigned)width, (unsigned)height, quality,
             (unsigned)out_size);
    return ESP_OK;

done:
    lv_draw_buf_destroy(snapshot);
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
}

esp_err_t http_server_register_screen_routes(httpd_handle_t server)
{
    if (s_encoder_lock == NULL) {
        s_encoder_lock = xSemaphoreCreateMutex();
        if (s_encoder_lock == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    static const httpd_uri_t handler = {
        .uri = "/api/screen.jpg",
        .method = HTTP_GET,
        .handler = screen_jpeg_handler,
    };
    return http_server_register_guarded_uri(server, &handler, HTTP_GUARD_CONSOLE);
}
