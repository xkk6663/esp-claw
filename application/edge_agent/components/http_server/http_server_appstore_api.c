/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "http_server_priv.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app_registry.h"
#include "claw_cap.h"
#include "esp_log.h"

#define APPSTORE_TAG                 "http_appstore"
#define APPSTORE_SERVER              "https://skills-lab.esp-claw.com"
#define APPSTORE_CATALOG_URL         APPSTORE_SERVER "/raw/apps-data.json"
#define APPSTORE_WORKER_PATH         "/system/apps/app_store/scripts/store_worker.lua"
#define APPSTORE_JOB_NAME            "console_appstore"
#define APPSTORE_JOB_EXCLUSIVE       "app_store_worker"
#define APPSTORE_JOB_TIMEOUT_MS      600000
#define APPSTORE_CATALOG_TIMEOUT_MS  20000
#define APPSTORE_RESULT_MAX_BYTES    8192
#define APPSTORE_CATALOG_MAX_BYTES   262144

typedef struct {
    cJSON *items;
    const char *storage_base;
} app_list_ctx_t;

typedef struct {
    const char *app_id;
    bool found;
    bool readonly;
} app_lookup_ctx_t;

static bool ensure_dir(const char *path)
{
    char tmp[HTTP_SERVER_PATH_MAX];
    size_t len = path ? strlen(path) : 0;

    if (!path || len == 0 || len >= sizeof(tmp)) {
        return false;
    }
    strlcpy(tmp, path, sizeof(tmp));
    if (tmp[len - 1] == '/') {
        tmp[len - 1] = '\0';
    }

    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') {
            continue;
        }
        *p = '\0';
        struct stat st = {0};
        if (stat(tmp, &st) == 0) {
            if (!S_ISDIR(st.st_mode)) {
                return false;
            }
        } else if (mkdir(tmp, 0777) != 0 && errno != EEXIST) {
            return false;
        }
        *p = '/';
    }
    return mkdir(tmp, 0777) == 0 || errno == EEXIST;
}

static bool app_list_add(const app_registry_entry_t *entry, void *user_ctx)
{
    app_list_ctx_t *ctx = (app_list_ctx_t *)user_ctx;
    cJSON *item = cJSON_CreateObject();

    if (!item) {
        return false;
    }
    http_server_json_add_string(item, "id", entry->app_id);
    http_server_json_add_string(item, "name", entry->display_name);
    http_server_json_add_string(item, "entry", entry->entry);
    cJSON_AddBoolToObject(item, "builtin",
                         entry->manage_mode == APP_REGISTRY_MANAGE_MODE_READONLY);
    cJSON_AddBoolToObject(item, "installed",
                         entry->manage_mode == APP_REGISTRY_MANAGE_MODE_RUNTIME);
    cJSON_AddBoolToObject(item, "visible", entry->visible);
    cJSON_AddNumberToObject(item, "order", (double)entry->order);

    if (entry->manage_mode == APP_REGISTRY_MANAGE_MODE_RUNTIME &&
            entry->icon && entry->icon[0] &&
            ctx->storage_base && ctx->storage_base[0]) {
        size_t base_len = strlen(ctx->storage_base);
        if (strncmp(entry->icon, ctx->storage_base, base_len) == 0) {
            char icon_url[HTTP_SERVER_PATH_MAX];
            snprintf(icon_url, sizeof(icon_url), "/files%s", entry->icon + base_len);
            http_server_json_add_string(item, "icon_url", icon_url);
        }
    }

    cJSON_AddItemToArray(ctx->items, item);
    return true;
}

static esp_err_t app_list_entry_cb(const app_registry_entry_t *entry, void *user_ctx)
{
    app_list_ctx_t *ctx = (app_list_ctx_t *)user_ctx;
    return app_list_add(entry, ctx) ? ESP_OK : ESP_ERR_NO_MEM;
}

static esp_err_t app_lookup_entry_cb(const app_registry_entry_t *entry, void *user_ctx)
{
    app_lookup_ctx_t *ctx = (app_lookup_ctx_t *)user_ctx;

    if (strcmp(entry->app_id, ctx->app_id) == 0) {
        ctx->found = true;
        ctx->readonly = entry->manage_mode == APP_REGISTRY_MANAGE_MODE_READONLY;
    }
    return ESP_OK;
}

static void send_json_error(httpd_req_t *req, const char *status, const char *message)
{
    cJSON *root = cJSON_CreateObject();

    if (!root) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
        return;
    }
    cJSON_AddBoolToObject(root, "ok", false);
    http_server_json_add_string(root, "error", message ? message : "request failed");
    httpd_resp_set_status(req, status);
    (void)http_server_send_json_response(req, root);
}

static esp_err_t send_file_json(httpd_req_t *req, const char *path)
{
    FILE *file = fopen(path, "rb");
    char *buffer = NULL;
    size_t len;

    if (!file) {
        send_json_error(req, "500 Internal Server Error", "catalog cache is not readable");
        return ESP_FAIL;
    }
    buffer = http_server_alloc_scratch_buffer();
    if (!buffer) {
        fclose(file);
        send_json_error(req, "500 Internal Server Error", "out of memory");
        return ESP_ERR_NO_MEM;
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    while ((len = fread(buffer, 1, HTTP_SERVER_SCRATCH_SIZE, file)) > 0) {
        if (httpd_resp_send_chunk(req, buffer, len) != ESP_OK) {
            free(buffer);
            fclose(file);
            return ESP_FAIL;
        }
    }
    free(buffer);
    fclose(file);
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t appstore_catalog_handler(httpd_req_t *req)
{
    char refresh[8] = {0};
    char cache_dir[HTTP_SERVER_PATH_MAX + 64];
    char cache_path[HTTP_SERVER_PATH_MAX + 96];
    char tmp_path[HTTP_SERVER_PATH_MAX + 96];
    http_server_ctx_t *server_ctx = http_server_ctx();

    (void)http_server_query_get(req, "refresh", refresh, sizeof(refresh));
    bool force_refresh = refresh[0] && strcmp(refresh, "0") != 0;

    snprintf(cache_dir, sizeof(cache_dir), "%s/cache/console_appstore",
             server_ctx->storage_base_path);
    snprintf(cache_path, sizeof(cache_path), "%s/catalog.json", cache_dir);
    snprintf(tmp_path, sizeof(tmp_path), "%s/catalog.tmp", cache_dir);

    struct stat st;
    if (!force_refresh && stat(cache_path, &st) == 0 && st.st_size > 0) {
        return send_file_json(req, cache_path);
    }
    if (!ensure_dir(cache_dir)) {
        send_json_error(req, "500 Internal Server Error", "failed to create catalog cache");
        return ESP_FAIL;
    }

    cJSON *input = cJSON_CreateObject();
    if (!input) {
        send_json_error(req, "500 Internal Server Error", "out of memory");
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(input, "url", APPSTORE_CATALOG_URL);
    cJSON_AddStringToObject(input, "method", "GET");
    cJSON_AddNumberToObject(input, "timeout_ms", APPSTORE_CATALOG_TIMEOUT_MS);
    cJSON_AddNumberToObject(input, "max_file_bytes", APPSTORE_CATALOG_MAX_BYTES);
    cJSON_AddStringToObject(input, "save_path", tmp_path);
    char *input_json = cJSON_PrintUnformatted(input);
    cJSON_Delete(input);
    if (!input_json) {
        send_json_error(req, "500 Internal Server Error", "out of memory");
        return ESP_ERR_NO_MEM;
    }

    char cap_out[512] = {0};
    claw_cap_call_context_t call_ctx = {
        .caller = CLAW_CAP_CALLER_CONSOLE,
        .channel = "console",
    };
    esp_err_t err = claw_cap_call("http_request", input_json, &call_ctx,
                                  cap_out, sizeof(cap_out));
    free(input_json);

    if (err != ESP_OK || strncmp(cap_out, "HTTP 200", 8) != 0) {
        ESP_LOGW(APPSTORE_TAG, "catalog refresh failed: err=%s output=%s",
                 esp_err_to_name(err), cap_out);
        (void)remove(tmp_path);
        char message[600];
        snprintf(message, sizeof(message),
                 "catalog refresh failed: %s",
                 cap_out[0] ? cap_out : esp_err_to_name(err));
        send_json_error(req, "502 Bad Gateway", message);
        return ESP_FAIL;
    }
    if (stat(tmp_path, &st) != 0 || st.st_size <= 0) {
        (void)remove(tmp_path);
        send_json_error(req, "502 Bad Gateway", "catalog download produced no file");
        return ESP_FAIL;
    }
    (void)remove(cache_path);
    if (rename(tmp_path, cache_path) != 0) {
        (void)remove(tmp_path);
        send_json_error(req, "500 Internal Server Error", "failed to finalize catalog cache");
        return ESP_FAIL;
    }

    return send_file_json(req, cache_path);
}

static esp_err_t apps_list_handler(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *items = cJSON_CreateArray();
    app_list_ctx_t ctx = {
        .items = items,
        .storage_base = http_server_ctx()->storage_base_path,
    };

    if (!root || !items) {
        cJSON_Delete(root);
        cJSON_Delete(items);
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddItemToObject(root, "items", items);

    esp_err_t err = app_registry_foreach(app_list_entry_cb, &ctx);
    if (err != ESP_OK) {
        cJSON_Delete(root);
        send_json_error(req, "500 Internal Server Error", "failed to read app registry");
        return err;
    }
    return http_server_send_json_response(req, root);
}

static esp_err_t apps_remove_handler(httpd_req_t *req)
{
    cJSON *body = NULL;
    char app_id[APP_REGISTRY_ID_MAX_LEN + 1] = {0};

    if (http_server_parse_json_body(req, &body) != ESP_OK) {
        send_json_error(req, "400 Bad Request", "invalid JSON body");
        return ESP_ERR_INVALID_ARG;
    }
    http_server_json_read_string(body, "id", app_id, sizeof(app_id));
    cJSON_Delete(body);

    if (!app_registry_id_is_valid(app_id)) {
        send_json_error(req, "400 Bad Request", "invalid app id");
        return ESP_ERR_INVALID_ARG;
    }

    app_lookup_ctx_t lookup = {.app_id = app_id};
    if (app_registry_foreach(app_lookup_entry_cb, &lookup) != ESP_OK || !lookup.found) {
        send_json_error(req, "404 Not Found", "app is not installed");
        return ESP_ERR_NOT_FOUND;
    }
    if (lookup.readonly) {
        send_json_error(req, "409 Conflict", "built-in apps cannot be removed");
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = app_registry_remove(app_id);
    if (err != ESP_OK) {
        send_json_error(req, "500 Internal Server Error", "failed to remove app");
        return err;
    }

    cJSON *resp = cJSON_CreateObject();
    if (!resp) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddBoolToObject(resp, "ok", true);
    http_server_json_add_string(resp, "id", app_id);
    return http_server_send_json_response(req, resp);
}

static esp_err_t appstore_install_handler(httpd_req_t *req)
{
    cJSON *body = NULL;
    char app_id[APP_REGISTRY_ID_MAX_LEN + 1] = {0};
    double requested_size = 0;
    http_server_ctx_t *server_ctx = http_server_ctx();
    char cache_dir[HTTP_SERVER_PATH_MAX + 64];
    char result_path[HTTP_SERVER_PATH_MAX + 96];

    if (http_server_parse_json_body(req, &body) != ESP_OK) {
        send_json_error(req, "400 Bad Request", "invalid JSON body");
        return ESP_ERR_INVALID_ARG;
    }
    http_server_json_read_string(body, "id", app_id, sizeof(app_id));
    cJSON *size_item = cJSON_GetObjectItemCaseSensitive(body, "size");
    if (cJSON_IsNumber(size_item)) {
        requested_size = size_item->valuedouble;
    }
    cJSON_Delete(body);

    if (!app_registry_id_is_valid(app_id)) {
        send_json_error(req, "400 Bad Request", "invalid app id");
        return ESP_ERR_INVALID_ARG;
    }

    app_lookup_ctx_t lookup = {.app_id = app_id};
    (void)app_registry_foreach(app_lookup_entry_cb, &lookup);
    if (lookup.found) {
        send_json_error(req, "409 Conflict",
                        lookup.readonly ? "built-in app is already present"
                                        : "app is already installed");
        return ESP_ERR_INVALID_STATE;
    }

    struct stat worker_st;
    if (stat(APPSTORE_WORKER_PATH, &worker_st) != 0) {
        send_json_error(req, "503 Service Unavailable", "App Store installer is not available");
        return ESP_ERR_NOT_FOUND;
    }

    snprintf(cache_dir, sizeof(cache_dir), "%s/cache/app_store",
             server_ctx->storage_base_path);
    snprintf(result_path, sizeof(result_path), "%s/result.json", cache_dir);
    if (!ensure_dir(cache_dir)) {
        send_json_error(req, "500 Internal Server Error", "failed to create install cache");
        return ESP_FAIL;
    }
    (void)remove(result_path);

    cJSON *args = cJSON_CreateObject();
    if (!args) {
        send_json_error(req, "500 Internal Server Error", "out of memory");
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(args, "action", "install");
    cJSON_AddStringToObject(args, "id", app_id);
    cJSON_AddNumberToObject(args, "size",
                            requested_size > 0 && requested_size < 67108864 ? requested_size : 0);
    cJSON_AddStringToObject(args, "server", APPSTORE_SERVER);
    cJSON_AddStringToObject(args, "language", "zh");
    cJSON_AddStringToObject(args, "queue", "console_appstore_progress");

    cJSON *input = cJSON_CreateObject();
    if (!input) {
        cJSON_Delete(args);
        send_json_error(req, "500 Internal Server Error", "out of memory");
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(input, "path", APPSTORE_WORKER_PATH);
    cJSON_AddItemToObject(input, "args", args);
    cJSON_AddNumberToObject(input, "timeout_ms", APPSTORE_JOB_TIMEOUT_MS);
    cJSON_AddStringToObject(input, "name", APPSTORE_JOB_NAME);
    cJSON_AddStringToObject(input, "exclusive", APPSTORE_JOB_EXCLUSIVE);
    char *input_json = cJSON_PrintUnformatted(input);
    cJSON_Delete(input);
    if (!input_json) {
        send_json_error(req, "500 Internal Server Error", "out of memory");
        return ESP_ERR_NO_MEM;
    }

    char lua_out[512] = {0};
    claw_cap_call_context_t call_ctx = {
        .caller = CLAW_CAP_CALLER_CONSOLE,
        .channel = "console",
    };
    esp_err_t err = claw_cap_call("lua_run_script_async", input_json, &call_ctx,
                                  lua_out, sizeof(lua_out));
    free(input_json);

    char job_id[16] = {0};
    const char *job_prefix = "Started Lua job ";
    const char *job_start = strstr(lua_out, job_prefix);
    if (job_start) {
        (void)sscanf(job_start + strlen(job_prefix), "%15s", job_id);
    }
    if (err != ESP_OK || job_id[0] == '\0') {
        ESP_LOGW(APPSTORE_TAG, "install start failed: err=%s output=%s",
                 esp_err_to_name(err), lua_out);
        char message[600];
        snprintf(message, sizeof(message),
                 "failed to start installer: %s",
                 lua_out[0] ? lua_out : esp_err_to_name(err));
        send_json_error(req, "409 Conflict", message);
        return err;
    }

    cJSON *resp = cJSON_CreateObject();
    if (!resp) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddBoolToObject(resp, "ok", true);
    http_server_json_add_string(resp, "id", app_id);
    http_server_json_add_string(resp, "job", job_id);
    return http_server_send_json_response(req, resp);
}

static cJSON *read_result_json(const char *path)
{
    FILE *file = NULL;
    struct stat st;
    char *buffer = NULL;
    cJSON *root = NULL;

    if (!path || stat(path, &st) != 0 || st.st_size <= 0 ||
            st.st_size > APPSTORE_RESULT_MAX_BYTES) {
        return NULL;
    }
    file = fopen(path, "rb");
    if (!file) {
        return NULL;
    }
    buffer = calloc(1, (size_t)st.st_size + 1);
    if (!buffer) {
        fclose(file);
        return NULL;
    }
    size_t read_len = fread(buffer, 1, (size_t)st.st_size, file);
    fclose(file);
    if (read_len == 0) {
        free(buffer);
        return NULL;
    }
    root = cJSON_Parse(buffer);
    free(buffer);
    return root;
}

static esp_err_t appstore_install_status_handler(httpd_req_t *req)
{
    char job_id[32] = {0};
    char status[24] = {0};
    char result_path[HTTP_SERVER_PATH_MAX + 96];

    if (http_server_query_get(req, "job", job_id, sizeof(job_id)) != ESP_OK ||
            !job_id[0]) {
        send_json_error(req, "400 Bad Request", "missing job id");
        return ESP_ERR_INVALID_ARG;
    }

    char *job_out = calloc(1, APPSTORE_RESULT_MAX_BYTES + 1);
    if (!job_out) {
        send_json_error(req, "500 Internal Server Error", "out of memory");
        return ESP_ERR_NO_MEM;
    }
    cJSON *job_input = cJSON_CreateObject();
    if (!job_input) {
        free(job_out);
        send_json_error(req, "500 Internal Server Error", "out of memory");
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(job_input, "job_id", job_id);
    char *job_input_json = cJSON_PrintUnformatted(job_input);
    cJSON_Delete(job_input);
    if (!job_input_json) {
        free(job_out);
        send_json_error(req, "500 Internal Server Error", "out of memory");
        return ESP_ERR_NO_MEM;
    }
    claw_cap_call_context_t call_ctx = {
        .caller = CLAW_CAP_CALLER_CONSOLE,
        .channel = "console",
    };
    esp_err_t err = claw_cap_call("lua_get_async_job", job_input_json, &call_ctx,
                                  job_out, APPSTORE_RESULT_MAX_BYTES);
    free(job_input_json);
    if (err != ESP_OK) {
        free(job_out);
        send_json_error(req, "404 Not Found", "installer job not found");
        return err;
    }

    const char *status_start = strstr(job_out, "status=");
    if (status_start) {
        (void)sscanf(status_start + strlen("status="), "%23s", status);
    }
    if (!status[0]) {
        free(job_out);
        send_json_error(req, "500 Internal Server Error", "installer job has no status");
        return ESP_FAIL;
    }

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        free(job_out);
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    http_server_json_add_string(root, "job", job_id);
    http_server_json_add_string(root, "status", status);

    if (strcmp(status, "done") == 0 || strcmp(status, "failed") == 0 ||
            strcmp(status, "timeout") == 0 || strcmp(status, "stopped") == 0) {
        snprintf(result_path, sizeof(result_path), "%s/cache/app_store/result.json",
                 http_server_ctx()->storage_base_path);
        cJSON *result = read_result_json(result_path);
        if (result) {
            cJSON *error_item = cJSON_GetObjectItemCaseSensitive(result, "error");
            cJSON *ok_item = cJSON_GetObjectItemCaseSensitive(result, "ok");
            if (cJSON_IsString(error_item) && error_item->valuestring[0]) {
                http_server_json_add_string(root, "error", error_item->valuestring);
            }
            if (cJSON_IsBool(ok_item) && !cJSON_IsTrue(ok_item)) {
                cJSON *failed = cJSON_CreateString("failed");
                if (failed) {
                    cJSON_ReplaceItemInObject(root, "status", failed);
                }
            }
            cJSON_AddItemToObject(root, "result", result);
        }
    }

    free(job_out);
    return http_server_send_json_response(req, root);
}

esp_err_t http_server_register_appstore_routes(httpd_handle_t server)
{
    static const httpd_uri_t catalog_uri = {
        .uri = "/api/appstore/catalog",
        .method = HTTP_GET,
        .handler = appstore_catalog_handler,
    };
    static const httpd_uri_t install_uri = {
        .uri = "/api/appstore/install",
        .method = HTTP_POST,
        .handler = appstore_install_handler,
    };
    static const httpd_uri_t status_uri = {
        .uri = "/api/appstore/install/status",
        .method = HTTP_GET,
        .handler = appstore_install_status_handler,
    };
    static const httpd_uri_t apps_uri = {
        .uri = "/api/apps",
        .method = HTTP_GET,
        .handler = apps_list_handler,
    };
    static const httpd_uri_t remove_uri = {
        .uri = "/api/apps/remove",
        .method = HTTP_POST,
        .handler = apps_remove_handler,
    };

    esp_err_t err = http_server_register_guarded_uri(server, &catalog_uri,
                                                     HTTP_GUARD_CONSOLE);
    if (err != ESP_OK) {
        return err;
    }
    err = http_server_register_guarded_uri(server, &install_uri, HTTP_GUARD_CONSOLE);
    if (err != ESP_OK) {
        return err;
    }
    err = http_server_register_guarded_uri(server, &status_uri, HTTP_GUARD_CONSOLE);
    if (err != ESP_OK) {
        return err;
    }
    err = http_server_register_guarded_uri(server, &apps_uri, HTTP_GUARD_CONSOLE);
    if (err != ESP_OK) {
        return err;
    }
    return http_server_register_guarded_uri(server, &remove_uri, HTTP_GUARD_CONSOLE);
}
