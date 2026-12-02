/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "cJSON.h"
#include <stdlib.h>
#include <string.h>
#include "app_config.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "http_server_priv.h"
#include "wifi_manager.h"

static const char *TAG = "http_portal";

static esp_err_t portal_send_error(httpd_req_t *req, const char *status, const char *message)
{
    cJSON *error = cJSON_CreateObject();
    if (!error) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    }
    cJSON_AddBoolToObject(error, "ok", false);
    cJSON_AddStringToObject(error, "error", message ? message : "request failed");
    httpd_resp_set_status(req, status);
    return http_server_send_json_response(req, error);
}

static esp_err_t portal_status_handler(httpd_req_t *req)
{
    app_config_t *config = calloc(1, sizeof(*config));
    if (!config) {
        return portal_send_error(req, "500 Internal Server Error", "no memory");
    }
    /*
     * Status must stay usable even if NVS is temporarily busy (for example
     * while the connect handler is saving the new credentials).
     */
    if (app_config_load(config) != ESP_OK) {
        memset(config, 0, sizeof(*config));
    }

    wifi_manager_status_t status = {0};
    wifi_manager_get_status(&status);

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        free(config);
        return portal_send_error(req, "500 Internal Server Error", "no memory");
    }
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddBoolToObject(root, "connected", status.sta_connected);
    cJSON_AddBoolToObject(root, "configured", status.sta_configured);
    cJSON_AddStringToObject(root, "ip", status.sta_ip ? status.sta_ip : "");
    cJSON_AddStringToObject(root, "ap_ssid", status.ap_ssid ? status.ap_ssid : "");
    cJSON_AddStringToObject(root, "ap_ip", status.ap_ip ? status.ap_ip : "");
    cJSON_AddStringToObject(root, "target_ssid", config->wifi_ssid);
    cJSON_AddStringToObject(root, "mode", status.mode ? status.mode : "");
    free(config);

    return http_server_send_json_response(req, root);
}

static esp_err_t portal_scan_handler(httpd_req_t *req)
{
    wifi_manager_scan_record_t records[20];
    uint16_t count = 0;
    esp_err_t err = wifi_manager_scan_aps(records, 20, &count);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "scan failed: %s", esp_err_to_name(err));
        cJSON *error = cJSON_CreateObject();
        if (!error) {
            return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
        }
        cJSON_AddBoolToObject(error, "ok", false);
        cJSON_AddStringToObject(error, "error", "scan failed");
        esp_err_t send_err = http_server_send_json_response(req, error);
        return send_err;
    }

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    }
    cJSON *networks = cJSON_AddArrayToObject(root, "networks");
    if (!networks) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    }
    cJSON_AddBoolToObject(root, "ok", true);
    for (uint16_t i = 0; i < count; ++i) {
        cJSON *item = cJSON_CreateObject();
        if (!item) {
            continue;
        }
        cJSON_AddStringToObject(item, "ssid", records[i].ssid);
        cJSON_AddNumberToObject(item, "rssi", records[i].rssi);
        cJSON_AddBoolToObject(item, "secure", records[i].authmode != WIFI_AUTH_OPEN);
        cJSON_AddItemToArray(networks, item);
    }

    err = http_server_send_json_response(req, root);
    return err;
}

static esp_err_t portal_connect_handler(httpd_req_t *req)
{
    cJSON *root = NULL;
    esp_err_t err = http_server_parse_json_body(req, &root);
    if (err != ESP_OK || !root) {
        return portal_send_error(req, "400 Bad Request", "invalid json");
    }

    app_config_t *config = calloc(1, sizeof(*config));
    if (!config) {
        cJSON_Delete(root);
        return portal_send_error(req, "500 Internal Server Error", "no memory");
    }

    err = app_config_load(config);
    if (err != ESP_OK) {
        cJSON_Delete(root);
        free(config);
        return portal_send_error(req, "500 Internal Server Error", "config load failed");
    }

    char ssid[APP_CONFIG_STR_LEN] = {0};
    char password[APP_CONFIG_STR_LEN] = {0};
    http_server_json_read_string(root, "ssid", ssid, sizeof(ssid));
    http_server_json_read_string(root, "password", password, sizeof(password));
    cJSON_Delete(root);

    if (ssid[0] == '\0') {
        free(config);
        return portal_send_error(req, "400 Bad Request", "wifi ssid is required");
    }

    /* Keep the existing AP settings; only replace the station credentials. */
    strlcpy(config->wifi_ssid, ssid, sizeof(config->wifi_ssid));
    strlcpy(config->wifi_password, password, sizeof(config->wifi_password));

    /* The provisioning AP is a plain-HTTP bootstrap interface. Close it as
     * soon as the STA link is up so the HTTPS console is never reachable
     * through the AP interface. */
    strlcpy(config->ap_behavior, "close_on_sta", sizeof(config->ap_behavior));

    const char *message = NULL;
    err = app_config_validate_wifi(config, &message);
    if (err != ESP_OK) {
        free(config);
        return portal_send_error(req, "400 Bad Request",
                                 message ? message : "invalid wifi config");
    }

    err = app_config_save(config);
    if (err != ESP_OK) {
        char detail[96];
        snprintf(detail, sizeof(detail), "save failed: %s", esp_err_to_name(err));
        free(config);
        return portal_send_error(req, "500 Internal Server Error", detail);
    }

    wifi_manager_config_t wifi = {
        .sta_ssid = config->wifi_ssid,
        .sta_password = config->wifi_password,
        .ap_ssid = config->ap_ssid,
        .ap_password = config->ap_password,
        .ap_behavior = config->ap_behavior,
    };

    /*
     * Send the acknowledgement before asking Wi-Fi to switch links. Once the
     * STA connects, close_on_sta tears the AP down and the client socket can
     * disappear; applying the config first would truncate this JSON response
     * and the browser would report "Unexpected end of JSON input".
     */
    cJSON *reply = cJSON_CreateObject();
    if (!reply) {
        free(config);
        return portal_send_error(req, "500 Internal Server Error", "no memory");
    }
    cJSON_AddBoolToObject(reply, "ok", true);
    cJSON_AddStringToObject(reply, "message", "connecting");
    /*
     * Close the socket after this response. The AP may be torn down a few
     * milliseconds later by close_on_sta; a keep-alive socket would make the
     * browser retry and land on a captive-portal HTML page.
     */
    httpd_resp_set_hdr(req, "Connection", "close");
    esp_err_t send_err = http_server_send_json_response(req, reply);
    if (send_err != ESP_OK) {
        free(config);
        return send_err;
    }

    /* Let lwIP flush and let the browser parse the JSON before the AP closes. */
    vTaskDelay(pdMS_TO_TICKS(500));

    err = wifi_manager_apply_sta_config(&wifi);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "apply STA config failed: %s", esp_err_to_name(err));
    }
    free(config);
    return ESP_OK;
}

esp_err_t http_server_register_portal_routes(httpd_handle_t server)
{
    const httpd_uri_t handlers[] = {
        { .uri = "/api/portal/status",  .method = HTTP_GET,  .handler = portal_status_handler },
        { .uri = "/api/portal/scan",    .method = HTTP_GET,  .handler = portal_scan_handler },
        { .uri = "/api/portal/connect", .method = HTTP_POST, .handler = portal_connect_handler },
    };

    for (size_t i = 0; i < sizeof(handlers) / sizeof(handlers[0]); ++i) {
        esp_err_t err = http_server_register_guarded_uri(server, &handlers[i], HTTP_GUARD_PORTAL);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static esp_err_t console_setup_handler(httpd_req_t *req)
{
    cJSON *root = NULL;
    esp_err_t err = http_server_parse_json_body(req, &root);
    if (err != ESP_OK || !root) {
        return portal_send_error(req, "400 Bad Request", "invalid json");
    }

    char password[sizeof(((app_config_t *)0)->console_password)];
    password[0] = '\0';
    http_server_json_read_string(root, "password", password, sizeof(password));
    cJSON_Delete(root);

    if (strlen(password) < 8) {
        return portal_send_error(req, "400 Bad Request",
                                 "password must be at least 8 characters");
    }

    app_config_t *config = calloc(1, sizeof(*config));
    if (!config) {
        return portal_send_error(req, "500 Internal Server Error", "no memory");
    }
    err = app_config_load(config);
    if (err != ESP_OK) {
        free(config);
        return portal_send_error(req, "500 Internal Server Error", "config load failed");
    }

    strlcpy(config->console_password, password, sizeof(config->console_password));
    err = app_config_save(config);
    free(config);

    cJSON *reply = cJSON_CreateObject();
    if (!reply) {
        return portal_send_error(req, "500 Internal Server Error", "no memory");
    }
    cJSON_AddBoolToObject(reply, "ok", err == ESP_OK);
    if (err == ESP_OK) {
        cJSON_AddStringToObject(reply, "message", "console password set");
    } else {
        cJSON_AddStringToObject(reply, "error", esp_err_to_name(err));
    }
    return http_server_send_json_response(req, reply);
}

esp_err_t http_server_register_setup_routes(httpd_handle_t server)
{
    const httpd_uri_t handler = {
        .uri = "/api/setup", .method = HTTP_POST, .handler = console_setup_handler,
    };
    return http_server_register_guarded_uri(server, &handler, HTTP_GUARD_SETUP);
}

static esp_err_t console_password_handler(httpd_req_t *req)
{
    cJSON *root = NULL;
    esp_err_t err = http_server_parse_json_body(req, &root);
    if (err != ESP_OK || !root) {
        return portal_send_error(req, "400 Bad Request", "invalid json");
    }

    char current[sizeof(((app_config_t *)0)->console_password)];
    char next[sizeof(((app_config_t *)0)->console_password)];
    current[0] = '\0';
    next[0] = '\0';
    http_server_json_read_string(root, "current_password", current, sizeof(current));
    http_server_json_read_string(root, "new_password", next, sizeof(next));
    cJSON_Delete(root);

    app_config_t *config = calloc(1, sizeof(*config));
    if (!config) {
        return portal_send_error(req, "500 Internal Server Error", "no memory");
    }
    err = app_config_load(config);
    if (err != ESP_OK) {
        free(config);
        return portal_send_error(req, "500 Internal Server Error", "config load failed");
    }

    if (current[0] == '\0' || strcmp(current, config->console_password) != 0) {
        free(config);
        return portal_send_error(req, "403 Forbidden", "current password is incorrect");
    }
    if (strlen(next) < 8 || strlen(next) >= sizeof(config->console_password)) {
        free(config);
        return portal_send_error(req, "400 Bad Request",
                                 "new password must be 8-63 characters");
    }
    if (strcmp(next, config->console_password) == 0) {
        free(config);
        return portal_send_error(req, "400 Bad Request",
                                 "new password must differ from current");
    }

    strlcpy(config->console_password, next, sizeof(config->console_password));
    err = app_config_save(config);
    if (err == ESP_OK) {
        http_server_set_console_cookie(req, config->console_password);
    }
    free(config);

    cJSON *reply = cJSON_CreateObject();
    if (!reply) {
        return portal_send_error(req, "500 Internal Server Error", "no memory");
    }
    cJSON_AddBoolToObject(reply, "ok", err == ESP_OK);
    if (err == ESP_OK) {
        cJSON_AddStringToObject(reply, "message", "password updated");
    } else {
        cJSON_AddStringToObject(reply, "error", esp_err_to_name(err));
    }
    return http_server_send_json_response(req, reply);
}

esp_err_t http_server_register_console_routes(httpd_handle_t server)
{
    const httpd_uri_t handler = {
        .uri = "/api/console/password", .method = HTTP_POST, .handler = console_password_handler,
    };
    return http_server_register_guarded_uri(server, &handler, HTTP_GUARD_CONSOLE);
}
