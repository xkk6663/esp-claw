/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_config.h"
#include "http_server_priv.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "wifi_manager.h"

#define GUARD_MAX_ROUTES 64
#define AUTH_HEADER_MAX  192
#define AUTH_VALUE_MAX   128

typedef struct {
    httpd_uri_t uri;
    http_guard_class_t guard;
    void *original_user_ctx;
    esp_err_t (*original_handler)(httpd_req_t *req);
} guard_route_t;

static guard_route_t s_guard_routes[GUARD_MAX_ROUTES];
static size_t s_guard_route_count;

static esp_err_t guarded_dispatch(httpd_req_t *req);

static esp_err_t send_status_json(httpd_req_t *req, const char *status, const char *message)
{
    char body[160];
    snprintf(body, sizeof(body), "{\"ok\":false,\"error\":\"%s\"}", message);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
}

static void base64_encode(const char *input, char *output, size_t output_size)
{
    static const char table[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t length = strlen(input);
    size_t out = 0;

    for (size_t i = 0; i < length && out + 4 < output_size; i += 3) {
        uint32_t chunk = (uint8_t)input[i] << 16;
        if (i + 1 < length) chunk |= (uint8_t)input[i + 1] << 8;
        if (i + 2 < length) chunk |= (uint8_t)input[i + 2];
        output[out++] = table[(chunk >> 18) & 0x3F];
        output[out++] = table[(chunk >> 12) & 0x3F];
        output[out++] = (i + 1 < length) ? table[(chunk >> 6) & 0x3F] : '=';
        output[out++] = (i + 2 < length) ? table[chunk & 0x3F] : '=';
    }
    if (out < output_size) {
        output[out] = '\0';
    }
}

bool http_server_request_is_ap(httpd_req_t *req)
{
    int fd = httpd_req_to_sockfd(req);
    if (fd < 0) {
        return false;
    }

    wifi_manager_status_t status = {0};
    wifi_manager_get_status(&status);
    if (!status.ap_active || !status.ap_ip || status.ap_ip[0] == '\0') {
        return false;
    }

    struct sockaddr_in local = {0};
    socklen_t len = sizeof(local);
    if (getsockname(fd, (struct sockaddr *)&local, &len) == 0) {
        char local_ip[16];
        strlcpy(local_ip, inet_ntoa(local.sin_addr), sizeof(local_ip));
        if (strcmp(local_ip, status.ap_ip) == 0) {
            return true;
        }
    }

    /*
     * On some lwIP/httpd builds getsockname() reports 0.0.0.0 for an accepted
     * socket. Fall back to the peer address: AP clients are inside the AP
     * subnet (192.168.4.0/24 by default), LAN clients are not.
     */
    struct sockaddr_in remote = {0};
    len = sizeof(remote);
    if (getpeername(fd, (struct sockaddr *)&remote, &len) != 0) {
        return false;
    }

    char remote_ip[16];
    strlcpy(remote_ip, inet_ntoa(remote.sin_addr), sizeof(remote_ip));

    char ap_prefix[16];
    strlcpy(ap_prefix, status.ap_ip, sizeof(ap_prefix));
    char *last_dot = strrchr(ap_prefix, '.');
    if (!last_dot || last_dot == ap_prefix) {
        return false;
    }
    *last_dot = '\0';
    size_t prefix_len = strlen(ap_prefix);
    return strncmp(remote_ip, ap_prefix, prefix_len) == 0 && remote_ip[prefix_len] == '.';
}

bool http_server_console_ready(void)
{
    app_config_t *config = calloc(1, sizeof(*config));
    if (!config) {
        return false;
    }
    bool ready = app_config_load(config) == ESP_OK && config->console_password[0] != '\0';
    free(config);
    return ready;
}

bool http_server_console_authorized(httpd_req_t *req)
{
    app_config_t *config = calloc(1, sizeof(*config));
    if (!config) {
        return false;
    }
    if (app_config_load(config) != ESP_OK || config->console_password[0] == '\0') {
        free(config);
        return false;
    }

    char credentials[AUTH_VALUE_MAX];
    snprintf(credentials, sizeof(credentials), "admin:%s", config->console_password);
    free(config);

    char expected[AUTH_VALUE_MAX];
    base64_encode(credentials, expected, sizeof(expected));

    char header[AUTH_HEADER_MAX];
    if (httpd_req_get_hdr_value_str(req, "Authorization", header, sizeof(header)) == ESP_OK) {
        if (strncmp(header, "Basic ", 6) == 0 && strcmp(header + 6, expected) == 0) {
            return true;
        }
    }

    char cookie[AUTH_HEADER_MAX];
    if (httpd_req_get_hdr_value_str(req, "Cookie", cookie, sizeof(cookie)) == ESP_OK) {
        const char *key = "espclaw_auth=";
        size_t key_len = strlen(key);
        char *found = strstr(cookie, key);
        if (found) {
            found += key_len;
            size_t value_len = strcspn(found, ";");
            if (value_len == strlen(expected) && strncmp(found, expected, value_len) == 0) {
                return true;
            }
        }
    }

    return false;
}

void http_server_set_console_cookie(httpd_req_t *req, const char *password)
{
    char credentials[AUTH_VALUE_MAX];
    char token[AUTH_VALUE_MAX];
    /*
     * httpd_resp_set_hdr() stores the value pointer until the response is
     * sent. The request is handled synchronously by one httpd task, so keep
     * this buffer static instead of returning a dangling stack pointer.
     */
    static char cookie[AUTH_HEADER_MAX];

    if (!req || !password || password[0] == '\0') {
        return;
    }
    snprintf(credentials, sizeof(credentials), "admin:%s", password);
    base64_encode(credentials, token, sizeof(token));
    snprintf(cookie, sizeof(cookie),
             "espclaw_auth=%s; Path=/; HttpOnly%s; SameSite=Strict",
             token, http_server_secure() ? "; Secure" : "");
    httpd_resp_set_hdr(req, "Set-Cookie", cookie);
}

static esp_err_t request_console_auth(httpd_req_t *req)
{
    if (http_server_console_authorized(req)) {
        app_config_t *config = calloc(1, sizeof(*config));
        if (config) {
            if (app_config_load(config) == ESP_OK && config->console_password[0] != '\0') {
                http_server_set_console_cookie(req, config->console_password);
            }
            free(config);
        }
        return ESP_OK;
    }
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"esp-claw console\"");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, "{\"ok\":false,\"error\":\"console password required\"}",
                           HTTPD_RESP_USE_STRLEN);
}

static esp_err_t redirect_setup(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "/setup");
    return httpd_resp_send(req, NULL, 0);
}

static guard_route_t *guard_route_get_or_add(const httpd_uri_t *uri, http_guard_class_t guard)
{
    for (size_t i = 0; i < s_guard_route_count; ++i) {
        guard_route_t *route = &s_guard_routes[i];
        if (route->guard == guard &&
            route->uri.method == uri->method &&
            route->original_user_ctx == uri->user_ctx &&
            route->original_handler == uri->handler &&
            strcmp(route->uri.uri, uri->uri) == 0) {
            return route;
        }
    }

    if (s_guard_route_count >= GUARD_MAX_ROUTES) {
        return NULL;
    }

    guard_route_t *route = &s_guard_routes[s_guard_route_count++];
    route->uri = *uri;
    route->guard = guard;
    route->original_user_ctx = uri->user_ctx;
    route->original_handler = uri->handler;
    route->uri.handler = guarded_dispatch;
    route->uri.user_ctx = route;
    return route;
}

static esp_err_t guarded_dispatch(httpd_req_t *req)
{
    guard_route_t *route = (guard_route_t *)req->user_ctx;
    if (!route) {
        return send_status_json(req, "500 Internal Server Error", "guard context missing");
    }

    bool is_ap = http_server_request_is_ap(req);
    bool secure = http_server_secure();
    /* While 443 is down, port 80 is the plain provisioning portal. Treat
     * every client as a portal client so a flaky lwIP getsockname()/peer
     * address cannot lock the user out of Wi-Fi setup. */
    bool portal_mode = is_ap || !secure;
    bool ready = http_server_console_ready();

    switch (route->guard) {
    case HTTP_GUARD_PUBLIC:
        break;
    case HTTP_GUARD_PORTAL:
        if (!portal_mode) {
            return send_status_json(req, "404 Not Found", "portal is AP-only");
        }
        break;
    case HTTP_GUARD_SETUP:
        if (portal_mode) {
            return send_status_json(req, "404 Not Found", "setup is LAN-only");
        }
        if (ready) {
            return send_status_json(req, "403 Forbidden", "console password already set");
        }
        break;
    case HTTP_GUARD_ASSET:
        if (portal_mode) {
            return http_server_send_portal_page(req);
        }
        if (!ready) {
            return redirect_setup(req);
        }
        {
            esp_err_t err = request_console_auth(req);
            if (err != ESP_OK) {
                return err;
            }
        }
        break;
    case HTTP_GUARD_CONSOLE:
        if (portal_mode) {
            return send_status_json(req, "403 Forbidden", "AP mode: Wi-Fi setup only");
        }
        if (!ready) {
            return send_status_json(req, "403 Forbidden", "console password not set; open /setup on LAN");
        }
        {
            esp_err_t err = request_console_auth(req);
            if (err != ESP_OK) {
                return err;
            }
        }
        break;
    default:
        return send_status_json(req, "500 Internal Server Error", "unknown guard");
    }

    void *saved_ctx = req->user_ctx;
    req->user_ctx = route->original_user_ctx;
    esp_err_t err = route->original_handler(req);
    req->user_ctx = saved_ctx;
    return err;
}

esp_err_t http_server_register_guarded_uri(httpd_handle_t server,
                                           const httpd_uri_t *uri,
                                           http_guard_class_t guard)
{
    if (!server || !uri || !uri->handler) {
        return ESP_ERR_INVALID_ARG;
    }

    guard_route_t *route = guard_route_get_or_add(uri, guard);
    if (!route) {
        return ESP_ERR_NO_MEM;
    }

    return httpd_register_uri_handler(server, &route->uri);
}
