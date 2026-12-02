/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "cap_wifi_control.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "claw_cap.h"
#include "esp_log.h"
#include "wifi_manager.h"

static const char *TAG = "cap_wifi_control";

#define CAP_WIFI_SCAN_MAX 32

static const char *cap_wifi_auth_name(wifi_auth_mode_t mode)
{
    switch (mode) {
    case WIFI_AUTH_OPEN:
        return "open";
    case WIFI_AUTH_WEP:
        return "wep";
    case WIFI_AUTH_WPA_PSK:
        return "wpa";
    case WIFI_AUTH_WPA2_PSK:
        return "wpa2";
    case WIFI_AUTH_WPA_WPA2_PSK:
        return "wpa/wpa2";
    case WIFI_AUTH_WPA2_ENTERPRISE:
        return "wpa2-enterprise";
    case WIFI_AUTH_WPA3_PSK:
        return "wpa3";
    case WIFI_AUTH_WPA2_WPA3_PSK:
        return "wpa2/wpa3";
    case WIFI_AUTH_WAPI_PSK:
        return "wapi";
    default:
        return "unknown";
    }
}

static bool cap_wifi_write_json(cJSON *root, char *output, size_t output_size)
{
    char *text;
    bool ok;

    if (!root || !output || output_size == 0) {
        return false;
    }
    text = cJSON_PrintUnformatted(root);
    if (!text) {
        return false;
    }
    ok = strlen(text) < output_size;
    if (ok) {
        strlcpy(output, text, output_size);
    } else {
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"response too large\"}");
    }
    cJSON_free(text);
    return ok;
}

static void cap_wifi_write_status(cJSON *root)
{
    wifi_manager_status_t status = {0};

    wifi_manager_get_status(&status);
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddBoolToObject(root, "enabled", status.enabled);
    cJSON_AddBoolToObject(root, "connected", status.sta_connected);
    cJSON_AddBoolToObject(root, "configured", status.sta_configured);
    cJSON_AddBoolToObject(root, "ap_active", status.ap_active);
    cJSON_AddStringToObject(root, "sta_ip", status.sta_ip ? status.sta_ip : "0.0.0.0");
    cJSON_AddStringToObject(root, "ap_ip", status.ap_ip ? status.ap_ip : "0.0.0.0");
    cJSON_AddStringToObject(root, "ap_ssid", status.ap_ssid ? status.ap_ssid : "");
    cJSON_AddStringToObject(root, "mode", status.mode ? status.mode : "off");
}

static esp_err_t cap_wifi_control_execute(const char *input_json,
                                          const claw_cap_call_context_t *ctx,
                                          char *output,
                                          size_t output_size)
{
    cJSON *input = NULL;
    cJSON *root = NULL;
    const char *action = "status";
    esp_err_t err = ESP_OK;

    (void)ctx;

    if (!output || output_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    input = cJSON_Parse(input_json ? input_json : "{}");
    if (!input || !cJSON_IsObject(input)) {
        cJSON_Delete(input);
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"invalid input json\"}");
        return ESP_ERR_INVALID_ARG;
    }

    cJSON *action_item = cJSON_GetObjectItem(input, "action");
    if (cJSON_IsString(action_item) && action_item->valuestring[0]) {
        action = action_item->valuestring;
    }

    root = cJSON_CreateObject();
    if (!root) {
        cJSON_Delete(input);
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"out of memory\"}");
        return ESP_ERR_NO_MEM;
    }

    if (strcmp(action, "status") == 0) {
        cap_wifi_write_status(root);
    } else if (strcmp(action, "scan") == 0) {
        wifi_manager_scan_record_t *records = calloc(CAP_WIFI_SCAN_MAX, sizeof(*records));
        if (!records) {
            cJSON_Delete(root);
            cJSON_Delete(input);
            snprintf(output, output_size, "{\"ok\":false,\"error\":\"out of memory\"}");
            return ESP_ERR_NO_MEM;
        }

        uint16_t count = 0;
        err = wifi_manager_scan_aps(records, CAP_WIFI_SCAN_MAX, &count);
        if (err == ESP_OK) {
            cJSON_AddBoolToObject(root, "ok", true);
            cJSON_AddNumberToObject(root, "count", count);
            cJSON *aps = cJSON_AddArrayToObject(root, "aps");
            if (!aps) {
                free(records);
                cJSON_Delete(root);
                cJSON_Delete(input);
                snprintf(output, output_size, "{\"ok\":false,\"error\":\"out of memory\"}");
                return ESP_ERR_NO_MEM;
            }
            for (uint16_t i = 0; i < count; i++) {
                cJSON *ap = cJSON_CreateObject();
                if (!ap) {
                    break;
                }
                cJSON_AddStringToObject(ap, "ssid", records[i].ssid);
                cJSON_AddNumberToObject(ap, "rssi", records[i].rssi);
                cJSON_AddNumberToObject(ap, "channel", records[i].primary);
                cJSON_AddStringToObject(ap, "auth", cap_wifi_auth_name(records[i].authmode));
                cJSON_AddItemToArray(aps, ap);
            }
        } else {
            cJSON_AddBoolToObject(root, "ok", false);
            cJSON_AddStringToObject(root, "error", "scan failed");
            cJSON_AddStringToObject(root, "code", esp_err_to_name(err));
        }
        free(records);
    } else if (strcmp(action, "set_enabled") == 0) {
        cJSON *enabled_item = cJSON_GetObjectItem(input, "enabled");
        if (!cJSON_IsBool(enabled_item)) {
            cJSON_AddBoolToObject(root, "ok", false);
            cJSON_AddStringToObject(root, "error", "missing enabled");
            err = ESP_ERR_INVALID_ARG;
        } else {
            err = wifi_manager_set_enabled(cJSON_IsTrue(enabled_item));
            cJSON_AddBoolToObject(root, "ok", err == ESP_OK);
            cJSON_AddBoolToObject(root, "enabled", cJSON_IsTrue(enabled_item));
            if (err != ESP_OK) {
                cJSON_AddStringToObject(root, "code", esp_err_to_name(err));
            }
        }
    } else if (strcmp(action, "connect") == 0) {
        cJSON *ssid_item = cJSON_GetObjectItem(input, "ssid");
        cJSON *password_item = cJSON_GetObjectItem(input, "password");
        const char *ssid = cJSON_IsString(ssid_item) ? ssid_item->valuestring : NULL;
        const char *password = cJSON_IsString(password_item) ? password_item->valuestring : NULL;

        if (!ssid || !ssid[0]) {
            cJSON_AddBoolToObject(root, "ok", false);
            cJSON_AddStringToObject(root, "error", "missing ssid");
            err = ESP_ERR_INVALID_ARG;
        } else {
            err = wifi_manager_connect_sta(ssid, password);
            cJSON_AddBoolToObject(root, "ok", err == ESP_OK);
            cJSON_AddBoolToObject(root, "connecting", err == ESP_OK);
            if (err != ESP_OK) {
                cJSON_AddStringToObject(root, "code", esp_err_to_name(err));
            }
        }
    } else {
        cJSON_AddBoolToObject(root, "ok", false);
        cJSON_AddStringToObject(root, "error", "unknown action");
        err = ESP_ERR_INVALID_ARG;
    }

    if (!cap_wifi_write_json(root, output, output_size) && err == ESP_OK) {
        err = ESP_ERR_NO_MEM;
    }
    cJSON_Delete(root);
    cJSON_Delete(input);
    return err;
}

static const claw_cap_descriptor_t s_wifi_control_descriptors[] = {
    {
        .id = "wifi_control",
        .name = "wifi_control",
        .family = "network",
        .description = "Inspect and control the device Wi-Fi radio. Actions: status, scan, set_enabled, connect.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json =
            "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\","
            "\"enum\":[\"status\",\"scan\",\"set_enabled\",\"connect\"]},"
            "\"enabled\":{\"type\":\"boolean\"},\"ssid\":{\"type\":\"string\"},"
            "\"password\":{\"type\":\"string\"}},\"required\":[\"action\"]}",
        .execute = cap_wifi_control_execute,
    },
};

static const claw_cap_group_t s_wifi_control_group = {
    .group_id = "cap_wifi_control",
    .descriptors = s_wifi_control_descriptors,
    .descriptor_count = sizeof(s_wifi_control_descriptors) /
                        sizeof(s_wifi_control_descriptors[0]),
};

esp_err_t cap_wifi_control_register_group(void)
{
    if (claw_cap_group_exists(s_wifi_control_group.group_id)) {
        return ESP_OK;
    }
    return claw_cap_register_group(&s_wifi_control_group);
}
