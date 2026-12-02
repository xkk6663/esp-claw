/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

extern const uint8_t index_html_gz_start[] asm("_binary_index_html_gz_start");
extern const uint8_t index_html_gz_end[]   asm("_binary_index_html_gz_end");

extern const uint8_t favicon_ico_start[] asm("_binary_favicon_ico_start");
extern const uint8_t favicon_ico_end[]   asm("_binary_favicon_ico_end");

extern const uint8_t portal_html_start[] asm("_binary_portal_html_start");
extern const uint8_t portal_html_end[]   asm("_binary_portal_html_end");

extern const uint8_t setup_html_start[] asm("_binary_setup_html_start");
extern const uint8_t setup_html_end[]   asm("_binary_setup_html_end");

esp_err_t http_server_send_portal_page(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return http_server_send_embedded_file(req,
                                          portal_html_start,
                                          portal_html_end,
                                          "text/html; charset=utf-8");
}

esp_err_t http_server_send_setup_page(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return http_server_send_embedded_file(req,
                                          setup_html_start,
                                          setup_html_end,
                                          "text/html; charset=utf-8");
}

static esp_err_t portal_page_handler(httpd_req_t *req)
{
    return http_server_send_portal_page(req);
}

static esp_err_t setup_page_handler(httpd_req_t *req)
{
    return http_server_send_setup_page(req);
}

static esp_err_t favicon_handler(httpd_req_t *req)
{
    return http_server_send_embedded_file(req,
                                          favicon_ico_start,
                                          favicon_ico_end,
                                          "image/x-icon");
}

static esp_err_t index_handler(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(req, "Vary", "Accept-Encoding");
    return http_server_send_embedded_file(req,
                                          index_html_gz_start,
                                          index_html_gz_end,
                                          "text/html; charset=utf-8");
}

esp_err_t http_server_register_assets_routes(httpd_handle_t server)
{
    const httpd_uri_t handlers[] = {
        { .uri = "/",           .method = HTTP_GET, .handler = index_handler },
        { .uri = "/index.html", .method = HTTP_GET, .handler = index_handler },
        { .uri = "/favicon.ico", .method = HTTP_GET, .handler = favicon_handler },
        { .uri = "/portal",     .method = HTTP_GET, .handler = portal_page_handler },
        { .uri = "/setup",      .method = HTTP_GET, .handler = setup_page_handler },
    };
    const http_guard_class_t guards[] = {
        HTTP_GUARD_ASSET,
        HTTP_GUARD_ASSET,
        HTTP_GUARD_PUBLIC,
        HTTP_GUARD_PORTAL,
        HTTP_GUARD_SETUP,
    };

    for (size_t i = 0; i < sizeof(handlers) / sizeof(handlers[0]); ++i) {
        esp_err_t err = http_server_register_guarded_uri(server, &handlers[i], guards[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
