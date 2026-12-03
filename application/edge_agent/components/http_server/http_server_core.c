/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"
#include "esp_https_server.h"
#include "esp_random.h"
#include "wifi_manager.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_heap_caps.h"

static const char *TAG = "http_server";
#define HTTP_SERVER_TASK_STACK_SIZE 16384
/* HTTPD reserves three sockets per server. Keep the portal small and leave
 * enough client slots for a browser's parallel TLS connections plus the
 * App Store worker and agent HTTP requests. */
#define HTTP_SERVER_PLAIN_SOCKETS 4
#define HTTP_SERVER_SECURE_SOCKETS 13

static http_server_ctx_t s_ctx;

extern const uint8_t console_crt_start[] asm("_binary_console_crt_start");
extern const uint8_t console_crt_end[]   asm("_binary_console_crt_end");
extern const uint8_t console_key_start[] asm("_binary_console_key_start");
extern const uint8_t console_key_end[]   asm("_binary_console_key_end");

http_server_ctx_t *http_server_ctx(void)
{
    return &s_ctx;
}

static bool http_server_uri_is_api(const char *uri);
static esp_err_t http_server_send_api_not_found(httpd_req_t *req);

esp_err_t http_server_captive_404_handler(httpd_req_t *req, httpd_err_code_t error)
{
    if (http_server_uri_is_api(req ? req->uri : NULL)) {
        return http_server_send_api_not_found(req);
    }

    http_server_wifi_status_t status = {0};
    esp_err_t err = s_ctx.services.get_wifi_status ? s_ctx.services.get_wifi_status(&status) : ESP_ERR_INVALID_STATE;
    if (err != ESP_OK || !status.ap_active || !http_server_request_is_ap(req)) {
        return httpd_resp_send_err(req, error, NULL);
    }

    const char *ap_ip = (status.ap_ip && status.ap_ip[0]) ? status.ap_ip : "192.168.4.1";
    char location[40];
    snprintf(location, sizeof(location), "http://%s/", ap_ip);

    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", location);
    httpd_resp_set_hdr(req, "Connection", "close");
    return httpd_resp_send(req, NULL, 0);
}

esp_err_t http_server_init(const http_server_config_t *config)
{
    if (!config || !config->storage_base_path || config->storage_base_path[0] != '/') {
        return ESP_ERR_INVALID_ARG;
    }
    if (!config->services.load_config || !config->services.save_config || !config->services.get_wifi_status) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(&s_ctx, 0, sizeof(s_ctx));
    strlcpy(s_ctx.storage_base_path, config->storage_base_path, sizeof(s_ctx.storage_base_path));
    s_ctx.services = config->services;
    // Identify this server lifetime without persisting state in NVS.
    snprintf(s_ctx.boot_id, sizeof(s_ctx.boot_id), "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
    return ESP_OK;
}

static void http_server_close_fn(httpd_handle_t hd, int sockfd)
{
    (void)hd;
    http_server_webim_ws_fd_remove(sockfd);
    close(sockfd);
}

static bool portal_path_is_denied(const char *uri)
{
    if (!uri) {
        return true;
    }
    return strncmp(uri, "/api/", 5) == 0 ||
           strncmp(uri, "/ws/", 4) == 0 ||
           strcmp(uri, "/setup") == 0;
}

static esp_err_t http_server_send_api_not_found(httpd_req_t *req)
{
    /*
     * An API client must never receive the captive-portal HTML page. A
     * mismatched method or URI used to fall through to the HTML 404 handler,
     * which browsers report as "Unexpected token < in JSON".
     */
    httpd_resp_set_status(req, "404 Not Found");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Connection", "close");
    return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"api route not found\"}");
}

static bool http_server_uri_is_api(const char *uri)
{
    return uri && strncmp(uri, "/api/", 5) == 0;
}

static esp_err_t https_redirect_handler(httpd_req_t *req)
{
    /* Port 80 is the plain provisioning portal until the station link is up
     * and 443 has been started. Do not send AP clients to a TLS endpoint:
     * they must get the readable captive portal page. */
    if (http_server_request_is_ap(req) || !s_ctx.secure) {
        if (portal_path_is_denied(req->uri)) {
            if (http_server_uri_is_api(req->uri)) {
                ESP_LOGW(TAG, "API route not matched: %s method=%d", req->uri, req->method);
                return http_server_send_api_not_found(req);
            }
            return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "not found");
        }
        return http_server_send_portal_page(req);
    }

    char host[64] = "192.168.4.1";
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) == ESP_OK) {
        char *colon = strchr(host, ':');
        if (colon) {
            *colon = '\0';
        }
    }

    char location[1024];
    snprintf(location, sizeof(location), "https://%s%s", host, req->uri);
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", location);
    httpd_resp_set_hdr(req, "Connection", "close");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t http_server_register_all_routes(httpd_handle_t server)
{
    ESP_RETURN_ON_ERROR(http_server_register_assets_routes(server), TAG, "Failed to register assets routes");
    ESP_RETURN_ON_ERROR(http_server_register_portal_routes(server), TAG, "Failed to register portal routes");
    ESP_RETURN_ON_ERROR(http_server_register_setup_routes(server), TAG, "Failed to register setup routes");
    ESP_RETURN_ON_ERROR(http_server_register_console_routes(server), TAG, "Failed to register console routes");
    ESP_RETURN_ON_ERROR(http_server_register_capabilities_routes(server), TAG, "Failed to register capability routes");
    ESP_RETURN_ON_ERROR(http_server_register_lua_modules_routes(server), TAG, "Failed to register Lua module routes");
    ESP_RETURN_ON_ERROR(http_server_register_config_routes(server), TAG, "Failed to register config routes");
    ESP_RETURN_ON_ERROR(http_server_register_status_routes(server), TAG, "Failed to register status routes");
    ESP_RETURN_ON_ERROR(http_server_register_screen_routes(server), TAG, "Failed to register screen routes");
    ESP_RETURN_ON_ERROR(http_server_register_files_routes(server), TAG, "Failed to register files routes");
    ESP_RETURN_ON_ERROR(http_server_register_appstore_routes(server), TAG, "Failed to register App Store routes");
#if CONFIG_APP_CLAW_LUA_MODULE_HTTP_SERVER
    ESP_RETURN_ON_ERROR(http_server_register_lua_app_routes(server), TAG, "Failed to register Lua app routes");
#endif
    ESP_RETURN_ON_ERROR(http_server_register_wechat_routes(server), TAG, "Failed to register WeChat routes");
    ESP_RETURN_ON_ERROR(http_server_register_webim_routes(server), TAG, "Failed to register Web IM routes");
    ESP_RETURN_ON_ERROR(http_server_register_webim_session_routes(server), TAG, "Failed to register session routes");
    ESP_RETURN_ON_ERROR(httpd_register_err_handler(server, HTTPD_404_NOT_FOUND, http_server_captive_404_handler),
                        TAG, "Failed to register captive 404 handler");
    return ESP_OK;
}

static uint32_t http_server_task_caps(uint32_t stack_size)
{
    uint32_t task_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) >= stack_size) {
        task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    }
#endif
    return task_caps;
}

esp_err_t http_server_start(void)
{
    if (s_ctx.plain_server) {
        return ESP_OK;
    }

    uint32_t task_caps = http_server_task_caps(HTTP_SERVER_TASK_STACK_SIZE);

    httpd_config_t plain_config = HTTPD_DEFAULT_CONFIG();
    plain_config.server_port = 80;
    plain_config.ctrl_port = HTTP_SERVER_CTRL_PORT;
    plain_config.max_uri_handlers = 8;
    plain_config.stack_size = HTTP_SERVER_TASK_STACK_SIZE;
    plain_config.max_open_sockets = HTTP_SERVER_PLAIN_SOCKETS;
    plain_config.lru_purge_enable = true;
    plain_config.task_caps = task_caps;
    plain_config.close_fn = http_server_close_fn;
    plain_config.uri_match_fn = httpd_uri_match_wildcard;

    ESP_RETURN_ON_ERROR(httpd_start(&s_ctx.plain_server, &plain_config), TAG, "Failed to start HTTP server");

    ESP_RETURN_ON_ERROR(http_server_register_portal_routes(s_ctx.plain_server),
                        TAG, "Failed to register AP portal API routes on HTTP");
    const httpd_uri_t redirect = {
        .uri = "/*",
        .method = HTTP_ANY,
        .handler = https_redirect_handler,
    };
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_ctx.plain_server, &redirect),
                        TAG, "Failed to register HTTP fallback handler");
    ESP_LOGI(TAG, "HTTP provisioning portal listening on port 80 (HTTPS console starts after STA connects)");
    return ESP_OK;
}

esp_err_t http_server_enable_https(void)
{
    if (s_ctx.server) {
        return ESP_OK;
    }
    if (!s_ctx.plain_server) {
        return ESP_ERR_INVALID_STATE;
    }

    wifi_manager_status_t wifi_status = {0};
    wifi_manager_get_status(&wifi_status);
    if (wifi_status.ap_active) {
        ESP_LOGW(TAG, "Refusing to start HTTPS while the provisioning AP is active");
        return ESP_ERR_INVALID_STATE;
    }

    uint32_t task_caps = http_server_task_caps(HTTP_SERVER_TASK_STACK_SIZE);

    httpd_ssl_config_t ssl_config = HTTPD_SSL_CONFIG_DEFAULT();
    ssl_config.port_secure = 443;
    ssl_config.httpd.ctrl_port = HTTP_SERVER_CTRL_PORT + 1;
    ssl_config.httpd.max_uri_handlers = 48;
    ssl_config.httpd.stack_size = HTTP_SERVER_TASK_STACK_SIZE;
    ssl_config.httpd.max_open_sockets = HTTP_SERVER_SECURE_SOCKETS;
    ssl_config.httpd.lru_purge_enable = true;
    ssl_config.httpd.task_caps = task_caps;
    ssl_config.httpd.close_fn = http_server_close_fn;
    ssl_config.httpd.uri_match_fn = httpd_uri_match_wildcard;
    ssl_config.servercert = console_crt_start;
    ssl_config.servercert_len = (size_t)(console_crt_end - console_crt_start);
    ssl_config.prvtkey_pem = console_key_start;
    ssl_config.prvtkey_len = (size_t)(console_key_end - console_key_start);

    esp_err_t err = httpd_ssl_start(&s_ctx.server, &ssl_config);
    if (err != ESP_OK) {
        s_ctx.server = NULL;
        s_ctx.secure = false;
        ESP_LOGE(TAG, "HTTPS start failed (%s); console stays on HTTP portal", esp_err_to_name(err));
        return err;
    }

    err = http_server_register_all_routes(s_ctx.server);
    if (err != ESP_OK) {
        http_server_webim_clear_server();
        httpd_stop(s_ctx.server);
        s_ctx.server = NULL;
        s_ctx.secure = false;
        ESP_LOGE(TAG, "Failed to register HTTPS routes: %s", esp_err_to_name(err));
        return err;
    }

    s_ctx.secure = true;
    ESP_LOGI(TAG, "HTTPS console listening on port 443");
    return ESP_OK;
}

esp_err_t http_server_disable_https(void)
{
    s_ctx.secure = false;
    http_server_webim_clear_server();
    if (!s_ctx.server) {
        return ESP_OK;
    }

    esp_err_t err = httpd_stop(s_ctx.server);
    s_ctx.server = NULL;
    ESP_LOGI(TAG, "HTTPS console stopped; provisioning portal remains on HTTP");
    return err;
}

bool http_server_secure(void)
{
    return s_ctx.secure;
}

esp_err_t http_server_stop(void)
{
    if (!s_ctx.server && !s_ctx.plain_server) {
        return ESP_OK;
    }

    http_server_webim_stop();
    esp_err_t err = ESP_OK;
    if (s_ctx.plain_server) {
        err = httpd_stop(s_ctx.plain_server);
        s_ctx.plain_server = NULL;
    }
    if (s_ctx.server) {
        esp_err_t ssl_err = httpd_stop(s_ctx.server);
        s_ctx.server = NULL;
        if (err == ESP_OK) {
            err = ssl_err;
        }
    }
    s_ctx.secure = false;
    return err;
}
