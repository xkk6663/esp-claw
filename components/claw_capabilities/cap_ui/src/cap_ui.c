/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "cap_ui.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "app_registry.h"
#include "cJSON.h"
#include "cap_lua.h"
#include "claw_cap.h"
#include "esp_check.h"
#include "esp_log.h"
#include "system_ui.h"

static const char *TAG = "cap_ui";

#define CAP_UI_APP_ARGS_MAX 512
#define CAP_UI_ACTION_ID_MAX 48
#define CAP_UI_ACTION_TIMEOUT_DEFAULT_MS 3000
#define CAP_UI_ACTION_TIMEOUT_MAX_MS 10000
#define CAP_UI_ACTIVE_JOB_MAX 8

typedef struct {
    const char *app_id;
    char app_id_copy[APP_REGISTRY_ID_MAX_LEN + 1];
    char path[CAP_LUA_JOB_PATH_MAX];
    char args[CAP_UI_APP_ARGS_MAX];
    bool found;
} cap_ui_app_lookup_t;

static esp_err_t cap_ui_lookup_app_cb(const app_registry_entry_t *entry, void *user_ctx)
{
    cap_ui_app_lookup_t *lookup = (cap_ui_app_lookup_t *)user_ctx;

    if (!entry || !lookup || lookup->found) {
        return ESP_OK;
    }
    if (!entry->visible || !entry->app_id || !entry->entry) {
        return ESP_OK;
    }
    if (strcmp(entry->app_id, lookup->app_id_copy) != 0) {
        return ESP_OK;
    }
    if (strlen(entry->entry) >= sizeof(lookup->path)) {
        return ESP_OK;
    }
    strlcpy(lookup->path, entry->entry, sizeof(lookup->path));
    strlcpy(lookup->args, entry->args_json ? entry->args_json : "",
            sizeof(lookup->args));
    lookup->found = true;
    return ESP_OK;
}

static bool cap_ui_lookup_app(const char *app_id, cap_ui_app_lookup_t *out)
{
    if (!app_id || !app_id[0] || !app_registry_id_is_valid(app_id) || !out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->app_id = app_id;
    strlcpy(out->app_id_copy, app_id, sizeof(out->app_id_copy));
    esp_err_t err = app_registry_foreach(cap_ui_lookup_app_cb, out);
    return err == ESP_OK && out->found;
}

static const char *cap_ui_job_status_name(cap_lua_job_status_t status)
{
    switch (status) {
    case CAP_LUA_JOB_QUEUED:  return "queued";
    case CAP_LUA_JOB_RUNNING: return "running";
    case CAP_LUA_JOB_DONE:    return "done";
    case CAP_LUA_JOB_FAILED:  return "failed";
    case CAP_LUA_JOB_TIMEOUT: return "timeout";
    case CAP_LUA_JOB_STOPPED: return "stopped";
    default:                  return "unknown";
    }
}

static esp_err_t cap_ui_execute_show_page(const char *input_json,
                                          const claw_cap_call_context_t *ctx,
                                          char *output,
                                          size_t output_size)
{
    cJSON *input = NULL;
    cJSON *page_item = NULL;
    const char *page = NULL;
    char page_buf[16] = {0};
    char stop_output[256] = {0};

    (void)ctx;
    if (!output || output_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!input_json || !input_json[0]) {
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"missing input\"}");
        return ESP_ERR_INVALID_ARG;
    }

    input = cJSON_Parse(input_json);
    if (!input || !cJSON_IsObject(input)) {
        cJSON_Delete(input);
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"invalid input json\"}");
        return ESP_ERR_INVALID_ARG;
    }
    page_item = cJSON_GetObjectItem(input, "page");
    if (!cJSON_IsString(page_item) || !page_item->valuestring) {
        cJSON_Delete(input);
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"page is required\"}");
        return ESP_ERR_INVALID_ARG;
    }
    page = page_item->valuestring;
    strlcpy(page_buf, page, sizeof(page_buf));
    page = page_buf;

    esp_err_t stop_err = cap_lua_stop_all_jobs("display", 1200, stop_output,
                                               sizeof(stop_output));
    if (stop_err != ESP_OK && stop_err != ESP_ERR_NOT_FOUND) {
        cJSON_Delete(input);
        snprintf(output, output_size,
                 "{\"ok\":false,\"error\":\"failed to stop display app: %s\"}",
                 stop_output[0] ? stop_output : esp_err_to_name(stop_err));
        return stop_err;
    }

    esp_err_t err;
    if (strcmp(page, "home") == 0) {
        err = system_ui_show_home();
    } else if (strcmp(page, "chat") == 0) {
        err = system_ui_show_chat();
    } else if (strcmp(page, "app_store") == 0) {
        err = system_ui_show_app_store();
    } else {
        cJSON_Delete(input);
        snprintf(output, output_size,
                 "{\"ok\":false,\"error\":\"unknown page, expected home|chat|app_store\"}");
        return ESP_ERR_INVALID_ARG;
    }

    cJSON_Delete(input);
    if (err != ESP_OK) {
        snprintf(output, output_size,
                 "{\"ok\":false,\"page\":\"%s\",\"error\":\"%s\"}",
                 page, esp_err_to_name(err));
        return err;
    }
    snprintf(output, output_size, "{\"ok\":true,\"page\":\"%s\"}", page);
    return ESP_OK;
}

static esp_err_t cap_ui_execute_launch_app(const char *input_json,
                                           const claw_cap_call_context_t *ctx,
                                           char *output,
                                           size_t output_size)
{
    cJSON *input = NULL;
    cJSON *app_item = NULL;
    cap_ui_app_lookup_t app = {0};
    char run_output[512] = {0};

    (void)ctx;
    if (!output || output_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!input_json || !input_json[0]) {
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"missing input\"}");
        return ESP_ERR_INVALID_ARG;
    }
    input = cJSON_Parse(input_json);
    if (!input || !cJSON_IsObject(input)) {
        cJSON_Delete(input);
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"invalid input json\"}");
        return ESP_ERR_INVALID_ARG;
    }
    app_item = cJSON_GetObjectItem(input, "app_id");
    if (!cJSON_IsString(app_item) || !app_item->valuestring) {
        cJSON_Delete(input);
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"app_id is required\"}");
        return ESP_ERR_INVALID_ARG;
    }

    if (!cap_ui_lookup_app(app_item->valuestring, &app)) {
        cJSON_Delete(input);
        snprintf(output, output_size,
                 "{\"ok\":false,\"error\":\"unknown or hidden app_id\"}");
        return ESP_ERR_NOT_FOUND;
    }

    esp_err_t err = cap_lua_run_script_async(app.path,
                                             app.args[0] ? app.args : NULL,
                                             0,
                                             app.app_id,
                                             "display",
                                             true,
                                             run_output,
                                             sizeof(run_output));
    cJSON_Delete(input);
    if (err != ESP_OK) {
        snprintf(output, output_size,
                 "{\"ok\":false,\"app_id\":\"%s\",\"error\":\"%s\"}",
                 app.app_id_copy, run_output[0] ? run_output : esp_err_to_name(err));
        return err;
    }

    snprintf(output, output_size,
             "{\"ok\":true,\"app_id\":\"%s\",\"page\":\"app\",\"message\":\"app launched\"}",
             app.app_id_copy);
    return ESP_OK;
}

static esp_err_t cap_ui_execute_active_app(const char *input_json,
                                           const claw_cap_call_context_t *ctx,
                                           char *output,
                                           size_t output_size)
{
    cap_lua_job_snapshot_t jobs[CAP_UI_ACTIVE_JOB_MAX] = {0};
    size_t count = cap_lua_collect_active_jobs(jobs, CAP_UI_ACTIVE_JOB_MAX);

    (void)input_json;
    (void)ctx;
    if (!output || output_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    for (size_t i = 0; i < count; i++) {
        if (jobs[i].exclusive[0] && strcmp(jobs[i].exclusive, "display") == 0) {
            snprintf(output, output_size,
                     "{\"ok\":true,\"page\":\"app\",\"app_id\":\"%s\",\"job_id\":\"%s\","
                     "\"status\":\"%s\"}",
                     jobs[i].name[0] ? jobs[i].name : "unknown",
                     jobs[i].job_id,
                     cap_ui_job_status_name(jobs[i].status));
            return ESP_OK;
        }
    }

    const char *page = "system";
    if (system_ui_is_chat_visible()) {
        page = "chat";
    } else if (system_ui_is_home_active()) {
        page = "home";
    }
    snprintf(output, output_size, "{\"ok\":true,\"page\":\"%s\"}", page);
    return ESP_OK;
}

static esp_err_t cap_ui_execute_stop_app(const char *input_json,
                                         const claw_cap_call_context_t *ctx,
                                         char *output,
                                         size_t output_size)
{
    char stop_output[256] = {0};

    (void)input_json;
    (void)ctx;
    if (!output || output_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t stop_err = cap_lua_stop_all_jobs("display", 2000, stop_output,
                                               sizeof(stop_output));
    if (stop_err == ESP_ERR_NOT_FOUND) {
        snprintf(output, output_size, "{\"ok\":true,\"stopped\":false}");
        return ESP_OK;
    }
    if (stop_err != ESP_OK) {
        snprintf(output, output_size,
                 "{\"ok\":false,\"stopped\":false,\"error\":\"%s\"}",
                 stop_output[0] ? stop_output : esp_err_to_name(stop_err));
        return stop_err;
    }

    esp_err_t err = system_ui_show_home();
    if (err != ESP_OK) {
        snprintf(output, output_size,
                 "{\"ok\":false,\"stopped\":true,\"error\":\"app stopped but home show failed: %s\"}",
                 esp_err_to_name(err));
        return err;
    }

    snprintf(output, output_size, "{\"ok\":true,\"stopped\":true,\"page\":\"home\"}");
    return ESP_OK;
}

static esp_err_t cap_ui_execute_app_action(const char *input_json,
                                           const claw_cap_call_context_t *ctx,
                                           char *output,
                                           size_t output_size)
{
    cJSON *input = NULL;
    cJSON *app_item = NULL;
    cJSON *action_item = NULL;
    cJSON *args_item = NULL;
    cJSON *timeout_item = NULL;
    cJSON *root = NULL;
    cJSON *parsed_result = NULL;
    char *args_json = NULL;
    char action_output[1024] = {0};
    char app_id[APP_REGISTRY_ID_MAX_LEN + 1] = {0};
    char action[CAP_UI_ACTION_ID_MAX] = {0};
    uint32_t timeout_ms = CAP_UI_ACTION_TIMEOUT_DEFAULT_MS;

    (void)ctx;
    if (!output || output_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!input_json || !input_json[0]) {
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"missing input\"}");
        return ESP_ERR_INVALID_ARG;
    }
    input = cJSON_Parse(input_json);
    if (!input || !cJSON_IsObject(input)) {
        cJSON_Delete(input);
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"invalid input json\"}");
        return ESP_ERR_INVALID_ARG;
    }
    app_item = cJSON_GetObjectItem(input, "app_id");
    action_item = cJSON_GetObjectItem(input, "action");
    args_item = cJSON_GetObjectItem(input, "args");
    timeout_item = cJSON_GetObjectItem(input, "timeout_ms");
    if (!cJSON_IsString(app_item) || !app_item->valuestring ||
            !cJSON_IsString(action_item) || !action_item->valuestring) {
        cJSON_Delete(input);
        snprintf(output, output_size,
                 "{\"ok\":false,\"error\":\"app_id and action are required\"}");
        return ESP_ERR_INVALID_ARG;
    }
    strlcpy(app_id, app_item->valuestring, sizeof(app_id));
    strlcpy(action, action_item->valuestring, sizeof(action));
    if (cJSON_IsNumber(timeout_item)) {
        double value = timeout_item->valuedouble;
        if (value >= 1 && value <= CAP_UI_ACTION_TIMEOUT_MAX_MS) {
            timeout_ms = (uint32_t)value;
        }
    }
    if (args_item) {
        args_json = cJSON_PrintUnformatted(args_item);
        if (!args_json) {
            cJSON_Delete(input);
            snprintf(output, output_size,
                     "{\"ok\":false,\"error\":\"failed to serialize args\"}");
            return ESP_ERR_NO_MEM;
        }
    }

    esp_err_t err = cap_lua_async_invoke_app_action(app_id,
                                                    action,
                                                    args_json,
                                                    timeout_ms,
                                                    action_output,
                                                    sizeof(action_output));
    cJSON_free(args_json);
    cJSON_Delete(input);

    root = cJSON_CreateObject();
    if (!root) {
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"out of memory\"}");
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddBoolToObject(root, "ok", err == ESP_OK);
    cJSON_AddStringToObject(root, "app_id", app_id);
    cJSON_AddStringToObject(root, "action", action);
    if (err == ESP_OK) {
        parsed_result = cJSON_Parse(action_output);
        if (parsed_result) {
            cJSON_AddItemToObject(root, "result", parsed_result);
        } else {
            cJSON_AddStringToObject(root, "result", action_output);
        }
    } else {
        cJSON_AddStringToObject(root, "error",
                                action_output[0] ? action_output : esp_err_to_name(err));
    }

    char *json_text = cJSON_PrintUnformatted(root);
    if (!json_text) {
        cJSON_Delete(root);
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"out of memory\"}");
        return ESP_ERR_NO_MEM;
    }
    snprintf(output, output_size, "%s", json_text);
    cJSON_free(json_text);
    cJSON_Delete(root);
    return err;
}

static const claw_cap_descriptor_t s_ui_descriptors[] = {
    {
        .id = "ui_show_page",
        .name = "ui_show_page",
        .family = "ui",
        .description = "Switch the device screen to a system page: home, chat, or app_store. "
                       "Stops any running display Lua app first. Root agent only.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM | CLAW_CAP_FLAG_ROOT_AGENT_ONLY,
        .input_schema_json = "{\"type\":\"object\",\"additionalProperties\":false,"
                             "\"properties\":{\"page\":{\"type\":\"string\","
                             "\"enum\":[\"home\",\"chat\",\"app_store\"]}},"
                             "\"required\":[\"page\"]}",
        .execute = cap_ui_execute_show_page,
    },
    {
        .id = "ui_launch_app",
        .name = "ui_launch_app",
        .family = "ui",
        .description = "Launch a visible Launcher app by app_id. Replaces any running "
                       "display app. Root agent only.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM | CLAW_CAP_FLAG_ROOT_AGENT_ONLY,
        .input_schema_json = "{\"type\":\"object\",\"additionalProperties\":false,"
                             "\"properties\":{\"app_id\":{\"type\":\"string\","
                             "\"description\":\"Launcher app id, for example dino or cloud_whack\"}},"
                             "\"required\":[\"app_id\"]}",
        .execute = cap_ui_execute_launch_app,
    },
    {
        .id = "ui_active_app",
        .name = "ui_active_app",
        .family = "ui",
        .description = "Report what is currently on screen: a running display app, the chat "
                       "page, the home page, or another system page. Root agent only.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM | CLAW_CAP_FLAG_ROOT_AGENT_ONLY,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{}}",
        .execute = cap_ui_execute_active_app,
    },
    {
        .id = "ui_stop_app",
        .name = "ui_stop_app",
        .family = "ui",
        .description = "Stop the running display app and return to the home page. Root agent only.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM | CLAW_CAP_FLAG_ROOT_AGENT_ONLY,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{}}",
        .execute = cap_ui_execute_stop_app,
    },
    {
        .id = "ui_app_action",
        .name = "ui_app_action",
        .family = "ui",
        .description = "Invoke a named semantic action exposed by a running Launcher app. "
                       "No screenshot or raw touch injection. Use ui_active_app first to get app_id. "
                       "Root agent only.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM | CLAW_CAP_FLAG_ROOT_AGENT_ONLY,
        .input_schema_json = "{\"type\":\"object\",\"additionalProperties\":false,"
                             "\"properties\":{\"app_id\":{\"type\":\"string\"},"
                             "\"action\":{\"type\":\"string\"},"
                             "\"args\":{\"type\":\"object\"},"
                             "\"timeout_ms\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":10000}},"
                             "\"required\":[\"app_id\",\"action\"]}",
        .execute = cap_ui_execute_app_action,
    },
};

static const claw_cap_group_t s_ui_group = {
    .group_id = "cap_ui",
    .descriptors = s_ui_descriptors,
    .descriptor_count = sizeof(s_ui_descriptors) / sizeof(s_ui_descriptors[0]),
};

esp_err_t cap_ui_register_group(void)
{
    if (claw_cap_group_exists(s_ui_group.group_id)) {
        return ESP_OK;
    }
    esp_err_t err = claw_cap_register_group(&s_ui_group);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "register group failed: %s", esp_err_to_name(err));
    }
    return err;
}
