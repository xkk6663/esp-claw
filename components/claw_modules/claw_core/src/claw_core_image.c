/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_core_image.h"
#include "claw_core_internal.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "claw_http.h"
#include "claw_paths.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "llm/claw_llm_http_transport.h"
#include "mbedtls/base64.h"

/* Image CDN URLs are signed and can exceed 4 KB with query parameters. The
 * HTTP client uses the same size for its request-line buffer, so keep enough
 * headroom for the full GET line. */
#define IMAGE_HTTP_BUFFER_SIZE 16384
#define IMAGE_DEFAULT_TIMEOUT_MS 120000U
#define IMAGE_DEFAULT_SIZE "768x1024"
#define IMAGE_AUTH_PREFIX "Bearer "

typedef struct {
    FILE *file;
    size_t bytes;
} image_file_sink_t;

static char *dup_printf(const char *fmt, ...)
{
    va_list args;
    va_list copy;
    int needed;
    char *buf;

    va_start(args, fmt);
    va_copy(copy, args);
    needed = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (needed < 0) {
        va_end(args);
        return NULL;
    }

    buf = calloc(1, (size_t)needed + 1);
    if (!buf) {
        va_end(args);
        return NULL;
    }
    vsnprintf(buf, (size_t)needed + 1, fmt, args);
    va_end(args);
    return buf;
}

static char *dup_or_default(const char *value, const char *fallback)
{
    return strdup(value && value[0] ? value : fallback);
}

void claw_core_image_config_free(claw_core_image_config_t *config)
{
    if (!config) {
        return;
    }
    free(config->vision_mode);
    free(config->vision_api_key);
    free(config->vision_base_url);
    free(config->vision_model);
    free(config->gen_api_key);
    free(config->gen_base_url);
    free(config->gen_model);
    free(config->gen_size);
    memset(config, 0, sizeof(*config));
}

esp_err_t claw_core_image_config_copy(claw_core_image_config_t *dst,
                                      const claw_core_image_config_t *src)
{
    if (!dst || !src) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(dst, 0, sizeof(*dst));
    dst->vision_timeout_ms = src->vision_timeout_ms;
    dst->vision_max_tokens = src->vision_max_tokens;
    dst->gen_enabled = src->gen_enabled;
    dst->gen_timeout_ms = src->gen_timeout_ms;
    dst->vision_mode = dup_or_default(src->vision_mode, "main");
    dst->vision_api_key = strdup(src->vision_api_key ? src->vision_api_key : "");
    dst->vision_base_url = strdup(src->vision_base_url ? src->vision_base_url : "");
    dst->vision_model = strdup(src->vision_model ? src->vision_model : "");
    dst->gen_api_key = strdup(src->gen_api_key ? src->gen_api_key : "");
    dst->gen_base_url = strdup(src->gen_base_url ? src->gen_base_url : "");
    dst->gen_model = strdup(src->gen_model ? src->gen_model : "");
    dst->gen_size = dup_or_default(src->gen_size, IMAGE_DEFAULT_SIZE);

    if (!dst->vision_mode || !dst->vision_api_key || !dst->vision_base_url ||
            !dst->vision_model || !dst->gen_api_key || !dst->gen_base_url ||
            !dst->gen_model || !dst->gen_size) {
        claw_core_image_config_free(dst);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool claw_core_image_vision_uses_api(const claw_core_image_config_t *config)
{
    return config && config->vision_mode && strcmp(config->vision_mode, "api") == 0;
}

static char *build_images_url(const char *base_url)
{
    static const char *suffix = "/images/generations";
    size_t base_len;
    size_t suffix_len = strlen(suffix);
    char *url;

    if (!base_url || !base_url[0]) {
        return NULL;
    }
    base_len = strlen(base_url);
    while (base_len > 0 && base_url[base_len - 1] == '/') {
        base_len--;
    }
    if (base_len >= suffix_len &&
            strcmp(base_url + base_len - suffix_len, suffix) == 0) {
        return strdup(base_url);
    }

    url = malloc(base_len + suffix_len + 1);
    if (!url) {
        return NULL;
    }
    memcpy(url, base_url, base_len);
    memcpy(url + base_len, suffix, suffix_len + 1);
    return url;
}

static esp_err_t image_file_receive(const char *data, size_t size, void *ctx)
{
    image_file_sink_t *sink = (image_file_sink_t *)ctx;
    if (!sink || !sink->file || !data || size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (fwrite(data, 1, size, sink->file) != size) {
        return ESP_FAIL;
    }
    sink->bytes += size;
    return ESP_OK;
}

static esp_err_t download_image(const char *url,
                                const char *path,
                                uint32_t timeout_ms,
                                char **out_error_message)
{
    esp_http_client_config_t config = {0};
    esp_http_client_handle_t client = NULL;
    claw_endpoint_request_t budget;
    image_file_sink_t sink = {0};
    esp_err_t err = ESP_OK;
    int status = 0;

    sink.file = fopen(path, "wb");
    if (!sink.file) {
        *out_error_message = dup_printf("Failed to open %s for writing", path);
        return ESP_FAIL;
    }

    config.url = url;
    config.is_async = true;
    config.timeout_ms = timeout_ms;
    config.buffer_size = IMAGE_HTTP_BUFFER_SIZE;
    config.buffer_size_tx = IMAGE_HTTP_BUFFER_SIZE;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    client = esp_http_client_init(&config);
    if (!client) {
        *out_error_message = dup_printf("Failed to create image download client");
        err = ESP_FAIL;
        goto cleanup;
    }

    err = esp_http_client_set_method(client, HTTP_METHOD_GET);
    if (err != ESP_OK) {
        *out_error_message = dup_printf("Failed to configure image download");
        goto cleanup;
    }

    claw_endpoint_request_init(&budget, timeout_ms, NULL, NULL);
    err = claw_http_send(client, "", &budget, image_file_receive, &sink);
    if (err != ESP_OK) {
        *out_error_message = dup_printf("Image download failed: %s", esp_err_to_name(err));
        goto cleanup;
    }

    status = esp_http_client_get_status_code(client);
    if (status != 200) {
        *out_error_message = dup_printf("Image download returned HTTP %d", status);
        err = ESP_FAIL;
        goto cleanup;
    }
    if (sink.bytes == 0) {
        *out_error_message = dup_printf("Image download returned no data");
        err = ESP_FAIL;
        goto cleanup;
    }

cleanup:
    if (sink.file) {
        fclose(sink.file);
        sink.file = NULL;
    }
    if (client) {
        esp_http_client_cleanup(client);
    }
    if (err != ESP_OK) {
        (void)unlink(path);
    }
    return err;
}

static esp_err_t write_image_bytes(const unsigned char *bytes,
                                   size_t byte_count,
                                   const char *path,
                                   char **out_error_message)
{
    FILE *file = fopen(path, "wb");
    if (!file) {
        *out_error_message = dup_printf("Failed to open %s for writing", path);
        return ESP_FAIL;
    }
    if (byte_count && fwrite(bytes, 1, byte_count, file) != byte_count) {
        fclose(file);
        *out_error_message = dup_printf("Failed to write %s", path);
        (void)unlink(path);
        return ESP_FAIL;
    }
    fclose(file);
    return ESP_OK;
}

static const char *sniff_image_extension(const char *path)
{
    unsigned char header[12] = {0};
    FILE *file = fopen(path, "rb");
    size_t read_count;

    if (!file) {
        return NULL;
    }
    read_count = fread(header, 1, sizeof(header), file);
    fclose(file);
    if (read_count >= 8 && memcmp(header, "\x89PNG\r\n\x1a\n", 8) == 0) {
        return ".png";
    }
    if (read_count >= 3 && header[0] == 0xFF && header[1] == 0xD8 && header[2] == 0xFF) {
        return ".jpg";
    }
    if (read_count >= 12 && memcmp(header, "RIFF", 4) == 0 &&
            memcmp(header + 8, "WEBP", 4) == 0) {
        return ".webp";
    }
    return NULL;
}

static bool extension_matches(const char *path, const char *extension)
{
    const char *dot = strrchr(path, '.');
    if (!dot) {
        return false;
    }
    if (strcasecmp(dot, extension) == 0) {
        return true;
    }
    return strcmp(extension, ".jpg") == 0 && strcasecmp(dot, ".jpeg") == 0;
}

static char *normalize_image_path(const char *path)
{
    const char *extension = sniff_image_extension(path);
    char *normalized;
    const char *slash;
    const char *dot;
    size_t base_len;

    if (!extension || extension_matches(path, extension)) {
        return strdup(path);
    }

    slash = strrchr(path, '/');
    dot = strrchr(path, '.');
    if (dot && slash && dot < slash) {
        dot = NULL;
    }
    base_len = dot ? (size_t)(dot - path) : strlen(path);
    normalized = malloc(base_len + strlen(extension) + 1);
    if (!normalized) {
        return strdup(path);
    }
    memcpy(normalized, path, base_len);
    strcpy(normalized + base_len, extension);
    (void)unlink(normalized);
    if (rename(path, normalized) != 0) {
        free(normalized);
        return strdup(path);
    }
    return normalized;
}

esp_err_t claw_core_image_generate(claw_core_handle_t core,
                                   const char *prompt,
                                   const char *save_path,
                                   char **out_path,
                                   char **out_error_message)
{
    claw_core_image_config_t *cfg = NULL;
    cJSON *root = NULL;
    cJSON *item = NULL;
    cJSON *url_item = NULL;
    cJSON *b64_item = NULL;
    char *url = NULL;
    char *auth = NULL;
    char *body = NULL;
    char *actual_path = NULL;
    char *download_path = NULL;
    char default_path[128];
    const char *requested_path = save_path;
    claw_llm_http_header_t header = {0};
    claw_llm_http_json_request_t request = {0};
    claw_llm_http_response_t response = {0};
    esp_err_t err = ESP_FAIL;
    uint32_t timeout_ms;
    bool locked = false;

    if (out_path) {
        *out_path = NULL;
    }
    if (out_error_message) {
        *out_error_message = NULL;
    }
    if (!core || !prompt || !prompt[0] || !out_path || !out_error_message) {
        return ESP_ERR_INVALID_ARG;
    }
    if (core->image_lock) {
        xSemaphoreTake(core->image_lock, portMAX_DELAY);
        locked = true;
    }
    cfg = &core->image_config;
    if (!cfg->gen_enabled) {
        *out_error_message = dup_printf("Image generation is disabled in settings");
        err = ESP_ERR_NOT_SUPPORTED;
        goto cleanup;
    }
    if (!cfg->gen_api_key || !cfg->gen_api_key[0] ||
            !cfg->gen_base_url || !cfg->gen_base_url[0] ||
            !cfg->gen_model || !cfg->gen_model[0]) {
        *out_error_message = dup_printf("Image generation API is not fully configured");
        err = ESP_ERR_INVALID_STATE;
        goto cleanup;
    }

    if (!requested_path) {
        if (claw_paths_join(CLAW_PATH_DATA, "generated.png", default_path,
                            sizeof(default_path)) != ESP_OK) {
            *out_error_message = dup_printf("Failed to build image output path");
            goto cleanup;
        }
        requested_path = default_path;
    }
    download_path = dup_printf("%s.part", requested_path);
    if (!download_path) {
        *out_error_message = dup_printf("Out of memory building temporary image path");
        err = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    url = build_images_url(cfg->gen_base_url);
    root = cJSON_CreateObject();
    if (!url || !root) {
        *out_error_message = dup_printf("Out of memory building image request");
        err = ESP_ERR_NO_MEM;
        goto cleanup;
    }
    cJSON_AddStringToObject(root, "model", cfg->gen_model);
    cJSON_AddStringToObject(root, "prompt", prompt);
    if (strstr(cfg->gen_base_url, "siliconflow") != NULL) {
        cJSON_AddStringToObject(root, "image_size",
                                cfg->gen_size && cfg->gen_size[0] ? cfg->gen_size : IMAGE_DEFAULT_SIZE);
        cJSON_AddNumberToObject(root, "batch_size", 1);
    } else {
        cJSON_AddNumberToObject(root, "n", 1);
        cJSON_AddStringToObject(root, "size",
                                cfg->gen_size && cfg->gen_size[0] ? cfg->gen_size : IMAGE_DEFAULT_SIZE);
        cJSON_AddStringToObject(root, "response_format", "url");
    }
    body = cJSON_PrintUnformatted(root);
    if (!body) {
        *out_error_message = dup_printf("Out of memory serializing image request");
        err = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    auth = malloc(strlen(cfg->gen_api_key) + sizeof(IMAGE_AUTH_PREFIX));
    if (!auth) {
        *out_error_message = dup_printf("Out of memory building image auth header");
        err = ESP_ERR_NO_MEM;
        goto cleanup;
    }
    sprintf(auth, IMAGE_AUTH_PREFIX "%s", cfg->gen_api_key);
    header.name = "Authorization";
    header.value = auth;
    timeout_ms = cfg->gen_timeout_ms ? cfg->gen_timeout_ms : IMAGE_DEFAULT_TIMEOUT_MS;
    request.url = url;
    request.body = body;
    request.timeout_ms = timeout_ms;
    request.headers = &header;
    request.header_count = 1;

    err = claw_llm_http_post_json(&request, &response, out_error_message);
    if (err != ESP_OK) {
        goto cleanup;
    }

    {
        cJSON *parsed = cJSON_Parse(response.body);
        cJSON *data = NULL;
        if (!parsed) {
            *out_error_message = dup_printf("Image API returned invalid JSON");
            err = ESP_FAIL;
            goto cleanup;
        }
        data = cJSON_GetObjectItem(parsed, "data");
        if (!cJSON_IsArray(data)) {
            data = cJSON_GetObjectItem(parsed, "images");
        }
        item = cJSON_IsArray(data) ? cJSON_GetArrayItem(data, 0) : NULL;
        if (!item) {
            *out_error_message = dup_printf("Image API returned no image data");
            cJSON_Delete(parsed);
            err = ESP_FAIL;
            goto cleanup;
        }
        url_item = cJSON_GetObjectItem(item, "url");
        b64_item = cJSON_GetObjectItem(item, "b64_json");
        if (cJSON_IsString(url_item) && url_item->valuestring[0]) {
            err = download_image(url_item->valuestring, download_path, timeout_ms,
                                 out_error_message);
        } else if (cJSON_IsString(b64_item) && b64_item->valuestring[0]) {
            size_t b64_len = strlen(b64_item->valuestring);
            size_t decoded_len = b64_len + 1;
            unsigned char *decoded = malloc(decoded_len);

            if (!decoded) {
                *out_error_message = dup_printf("Out of memory decoding image data");
                cJSON_Delete(parsed);
                err = ESP_ERR_NO_MEM;
                goto cleanup;
            }
            if (mbedtls_base64_decode(decoded, decoded_len, &decoded_len,
                                      (const unsigned char *)b64_item->valuestring,
                                      b64_len) != 0) {
                *out_error_message = dup_printf("Image API returned invalid base64 data");
                free(decoded);
                cJSON_Delete(parsed);
                err = ESP_FAIL;
                goto cleanup;
            }
            err = write_image_bytes(decoded, decoded_len, download_path, out_error_message);
            free(decoded);
        } else {
            *out_error_message = dup_printf("Image API response has no url or b64_json");
            cJSON_Delete(parsed);
            err = ESP_FAIL;
            goto cleanup;
        }
        cJSON_Delete(parsed);
    }

    if (err != ESP_OK) {
        goto cleanup;
    }
    /* The caller chose this output path; replace the previous image only
     * after the new bytes have arrived in the temporary file. */
    (void)unlink(requested_path);
    if (rename(download_path, requested_path) != 0) {
        *out_error_message = dup_printf("Failed to move generated image to %s", requested_path);
        err = ESP_FAIL;
        goto cleanup;
    }

    actual_path = normalize_image_path(requested_path);
    if (!actual_path) {
        *out_error_message = dup_printf("Failed to finalize image output path");
        err = ESP_ERR_NO_MEM;
        goto cleanup;
    }
    *out_path = actual_path;
    actual_path = NULL;
    err = ESP_OK;

cleanup:
    if (download_path) {
        (void)unlink(download_path);
        free(download_path);
    }
    free(actual_path);
    cJSON_Delete(root);
    free(url);
    free(auth);
    free(body);
    claw_llm_http_response_free(&response);
    if (locked) {
        xSemaphoreGive(core->image_lock);
    }
    return err;
}
