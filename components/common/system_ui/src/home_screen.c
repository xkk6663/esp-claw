/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_ui_private.h"

#include <stdio.h>
#include <time.h>

#include "display_service.h"
#include "esp_check.h"

#define SYSTEM_UI_HOME_CLOCK_CENTER_PCT 45
#define SYSTEM_UI_HOME_DATE_Y_PCT 56

typedef struct {
    int32_t pad;
    int32_t header_y;
    int32_t status_h;
    int32_t clock_y;
    int32_t clock_w;
    int32_t clock_h;
    int32_t date_y;
} system_ui_home_layout_t;

static system_ui_home_layout_t system_ui_home_layout(void)
{
    int32_t width = (int32_t)s_ui.width;
    int32_t height = (int32_t)s_ui.height;
    int32_t short_side = system_ui_short_side_from(s_ui.width, s_ui.height);
    int32_t header_y = system_ui_clamp_i32(short_side / 22, 10, 20);
    int32_t status_h = system_ui_clamp_i32(short_side / 9, 28, 42);
    int32_t clock_h = system_ui_clamp_i32(height * 30 / 100, 68, 118);
    int32_t clock_w = system_ui_clamp_i32(width - system_ui_clamp_i32(short_side / 8, 28, 64), 176, 380);
    int32_t clock_center_y = system_ui_clamp_i32(height * SYSTEM_UI_HOME_CLOCK_CENTER_PCT / 100, clock_h / 2 + 64, height - 48);
    int32_t date_y = system_ui_clamp_i32(height * SYSTEM_UI_HOME_DATE_Y_PCT / 100, clock_center_y + clock_h / 2 + 4, height - 42);

    return (system_ui_home_layout_t) {
        .pad = system_ui_clamp_i32(short_side / 16, 14, 30),
        .header_y = header_y,
        .status_h = status_h,
        .clock_y = clock_center_y - clock_h / 2,
        .clock_w = clock_w,
        .clock_h = clock_h,
        .date_y = date_y,
    };
}

static void system_ui_home_update_clock_locked(void)
{
    time_t now = time(NULL);
    struct tm tm_now = {0};
    char time_text[16];
    char date_text[32];

    if (now > 0 && localtime_r(&now, &tm_now)) {
        strftime(time_text, sizeof(time_text), "%H:%M", &tm_now);
        strftime(date_text, sizeof(date_text), "%a, %d %b", &tm_now);
    } else {
        snprintf(time_text, sizeof(time_text), "--:--");
        snprintf(date_text, sizeof(date_text), "---  --.--");
    }

    if (s_ui.time_label) {
        lv_label_set_text(s_ui.time_label, time_text);
    }
    if (s_ui.date_label) {
        lv_label_set_text(s_ui.date_label, date_text);
    }
}

static void system_ui_home_clock_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    system_ui_home_update_clock_locked();
}

void system_ui_home_update_locked(void)
{
    char status[96];
    if (s_ui.sta_connected && s_ui.ap_ssid[0]) {
        snprintf(status, sizeof(status), "WIFI ON  |  AP %s", s_ui.ap_ssid);
    } else if (s_ui.sta_connected) {
        snprintf(status, sizeof(status), "WIFI ON");
    } else if (s_ui.ap_ssid[0]) {
        snprintf(status, sizeof(status), "WIFI OFF  |  AP %s", s_ui.ap_ssid);
    } else {
        snprintf(status, sizeof(status), "WIFI OFF");
    }

    if (s_ui.status_label) {
        lv_label_set_text(s_ui.status_label, status);
    }
    system_ui_home_update_clock_locked();
}

static esp_err_t system_ui_home_create_status_bar_locked(const system_ui_home_layout_t *layout)
{
    int32_t status_w = system_ui_max_i32(80, (int32_t)s_ui.width - layout->pad * 2);
    lv_obj_t *bar = lv_obj_create(s_ui.home_tile);
    ESP_RETURN_ON_FALSE(bar != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create status bar failed");
    lv_obj_set_size(bar, (int32_t)s_ui.width - layout->pad * 2, layout->status_h);
    lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, layout->header_y - 2);
    lv_obj_set_style_bg_opa(bar, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

    /* Keep network state centered at the top as one compact status group. */
    s_ui.status_label = lv_label_create(bar);
    ESP_RETURN_ON_FALSE(s_ui.status_label != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create status failed");
    lv_obj_set_size(s_ui.status_label, status_w, layout->status_h);
    lv_label_set_long_mode(s_ui.status_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_color(s_ui.status_label, system_ui_color(SYSTEM_UI_COLOR_MUTED), 0);
    lv_obj_set_style_text_align(s_ui.status_label, LV_TEXT_ALIGN_CENTER, 0);
    system_ui_apply_font(s_ui.status_label);

    return ESP_OK;
}

static void system_ui_home_chat_app_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
        (void)system_ui_show_chat();
    }
}

static void system_ui_home_wifi_app_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
        esp_err_t err = system_ui_launcher_launch_app("wifi");
        if (err != ESP_OK) {
            ESP_LOGW(SYSTEM_UI_TAG, "Wi-Fi launcher entry not found: %s", esp_err_to_name(err));
        }
    }
}

static lv_obj_t *system_ui_home_native_card(lv_obj_t *parent, const char *title,
                                            const char *badge, lv_event_cb_t cb,
                                            int32_t card_w, int32_t card_h, int32_t icon_side)
{
    lv_obj_t *card = lv_obj_create(parent);
    if (!card) {
        return NULL;
    }
    lv_obj_set_size(card, card_w, card_h);
    lv_obj_set_style_radius(card, 8, 0);
    lv_obj_set_style_bg_color(card, system_ui_color(SYSTEM_UI_COLOR_PANEL), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(card, system_ui_color(SYSTEM_UI_COLOR_LINE), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    system_ui_add_click_feedback(card);
    lv_obj_add_event_cb(card, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *icon = lv_obj_create(card);
    if (icon) {
        lv_obj_set_size(icon, icon_side, icon_side);
        lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 6);
        lv_obj_set_style_radius(icon, 6, 0);
        lv_obj_set_style_bg_color(icon, system_ui_color(SYSTEM_UI_COLOR_SURFACE), 0);
        lv_obj_set_style_bg_opa(icon, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(icon, 0, 0);
        lv_obj_clear_flag(icon, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(icon, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *badge_label = lv_label_create(icon);
        if (badge_label) {
            lv_label_set_text(badge_label, badge);
            lv_obj_set_style_text_color(badge_label, system_ui_color(SYSTEM_UI_COLOR_TEXT), 0);
            system_ui_apply_font(badge_label);
            lv_obj_center(badge_label);
        }
    }

    lv_obj_t *label = lv_label_create(card);
    if (label) {
        lv_label_set_text(label, title);
        lv_obj_set_width(label, card_w - 10);
        lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_color(label, system_ui_color(SYSTEM_UI_COLOR_TEXT), 0);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        system_ui_apply_font(label);
        lv_obj_align(label, LV_ALIGN_BOTTOM_MID, 0, -4);
    }
    return card;
}

static void system_ui_home_app_store_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
        esp_err_t err = system_ui_launcher_launch_app_store();
        if (err != ESP_OK) {
            ESP_LOGW(SYSTEM_UI_TAG, "App Store launcher entry not found: %s", esp_err_to_name(err));
        }
    }
}

static esp_err_t system_ui_home_create_app_grid_locked(void)
{
    system_ui_home_layout_t layout = system_ui_home_layout();
    int32_t width = (int32_t)s_ui.width;
    int32_t height = (int32_t)s_ui.height;
    int32_t gap = 12;
    int32_t grid_x = layout.pad;
    int32_t card_h = 84;
    int32_t grid_w = width - layout.pad * 2;
    int32_t grid_y = height - card_h - 18;

    s_ui.home_grid = lv_obj_create(s_ui.home_tile);
    ESP_RETURN_ON_FALSE(s_ui.home_grid != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG,
                        "create home app grid failed");
    lv_obj_set_pos(s_ui.home_grid, grid_x, grid_y);
    lv_obj_set_size(s_ui.home_grid, grid_w, card_h);
    lv_obj_set_style_bg_opa(s_ui.home_grid, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ui.home_grid, 0, 0);
    lv_obj_set_style_pad_all(s_ui.home_grid, 0, 0);
    lv_obj_set_style_pad_column(s_ui.home_grid, gap, 0);
    lv_obj_set_flex_flow(s_ui.home_grid, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_ui.home_grid, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(s_ui.home_grid, LV_OBJ_FLAG_SCROLLABLE);

    int32_t card_w = (grid_w - gap * 2) / 3;
    int32_t icon_side = 44;

    ESP_RETURN_ON_FALSE(system_ui_home_native_card(s_ui.home_grid, "对话", "话",
                                                   system_ui_home_chat_app_cb,
                                                   card_w, card_h, icon_side) != NULL,
                        ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create chat app card failed");
    ESP_RETURN_ON_FALSE(system_ui_home_native_card(s_ui.home_grid, "WIFI", "网",
                                                   system_ui_home_wifi_app_cb,
                                                   card_w, card_h, icon_side) != NULL,
                        ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create wifi app card failed");
    ESP_RETURN_ON_FALSE(system_ui_home_native_card(s_ui.home_grid, "应用管理", "应",
                                                   system_ui_home_app_store_cb,
                                                   card_w, card_h, icon_side) != NULL,
                        ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create app store card failed");
    return ESP_OK;
}

static esp_err_t system_ui_create_home_tile_locked(void)
{
    system_ui_home_layout_t layout = system_ui_home_layout();
    lv_dir_t home_dir = (s_ui.launcher_page_count > 0 || SYSTEM_UI_TRAILING_PAGE_COUNT > 0)
                            ? LV_DIR_BOTTOM
                            : LV_DIR_NONE;
    /* Home is the first tile; the Android-style app list lives below it. */
    s_ui.home_tile = lv_tileview_add_tile(s_ui.tileview, 0, 0, home_dir);
    ESP_RETURN_ON_FALSE(s_ui.home_tile != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create home tile failed");
    lv_obj_set_style_bg_color(s_ui.home_tile, system_ui_color(SYSTEM_UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_ui.home_tile, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ui.home_tile, 0, 0);
    lv_obj_set_style_pad_all(s_ui.home_tile, 0, 0);
    lv_obj_clear_flag(s_ui.home_tile, LV_OBJ_FLAG_SCROLLABLE);
    system_ui_apply_font(s_ui.home_tile);

    ESP_RETURN_ON_ERROR(system_ui_home_create_status_bar_locked(&layout), SYSTEM_UI_TAG, "create status bar failed");

    s_ui.time_label = lv_label_create(s_ui.home_tile);
    ESP_RETURN_ON_FALSE(s_ui.time_label != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create time failed");
    lv_obj_set_size(s_ui.time_label, layout.clock_w, layout.clock_h);
    lv_label_set_long_mode(s_ui.time_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_color(s_ui.time_label, system_ui_color(SYSTEM_UI_COLOR_TEXT), 0);
    lv_obj_set_style_text_align(s_ui.time_label, LV_TEXT_ALIGN_CENTER, 0);
    system_ui_apply_clock_font(s_ui.time_label);
    lv_obj_align(s_ui.time_label, LV_ALIGN_TOP_MID, 0, layout.clock_y);

    s_ui.date_label = lv_label_create(s_ui.home_tile);
    ESP_RETURN_ON_FALSE(s_ui.date_label != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create date failed");
    lv_obj_set_width(s_ui.date_label, layout.clock_w);
    lv_obj_set_style_text_color(s_ui.date_label, system_ui_color(SYSTEM_UI_COLOR_MUTED), 0);
    lv_obj_set_style_text_align(s_ui.date_label, LV_TEXT_ALIGN_CENTER, 0);
    system_ui_apply_font(s_ui.date_label);
    lv_obj_align(s_ui.date_label, LV_ALIGN_TOP_MID, 0, layout.date_y);

    s_ui.home_clock_timer = lv_timer_create(system_ui_home_clock_timer_cb, 1000, NULL);
    ESP_RETURN_ON_FALSE(s_ui.home_clock_timer != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create home clock timer failed");
    ESP_RETURN_ON_ERROR(system_ui_home_create_app_grid_locked(), SYSTEM_UI_TAG,
                        "create home app grid failed");
    system_ui_home_update_locked();
    return ESP_OK;
}

esp_err_t system_ui_create_home_locked(void)
{
    ESP_RETURN_ON_ERROR(system_ui_launcher_load_locked(), SYSTEM_UI_TAG, "load launcher failed");

    s_ui.home_screen = lv_obj_create(NULL);
    ESP_RETURN_ON_FALSE(s_ui.home_screen != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create home failed");
    lv_obj_set_style_bg_color(s_ui.home_screen, system_ui_color(SYSTEM_UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_ui.home_screen, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ui.home_screen, 0, 0);
    lv_obj_set_style_pad_all(s_ui.home_screen, 0, 0);
    lv_obj_clear_flag(s_ui.home_screen, LV_OBJ_FLAG_SCROLLABLE);

    s_ui.tileview = lv_tileview_create(s_ui.home_screen);
    ESP_RETURN_ON_FALSE(s_ui.tileview != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create root tileview failed");
    lv_obj_set_size(s_ui.tileview, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(s_ui.tileview, 0, 0);
    lv_obj_set_style_bg_color(s_ui.tileview, system_ui_color(SYSTEM_UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_ui.tileview, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ui.tileview, 0, 0);
    lv_obj_set_style_pad_all(s_ui.tileview, 0, 0);
    lv_obj_set_scrollbar_mode(s_ui.tileview, LV_SCROLLBAR_MODE_OFF);

    ESP_RETURN_ON_ERROR(system_ui_create_home_tile_locked(), SYSTEM_UI_TAG, "create home tile failed");
    ESP_RETURN_ON_ERROR(system_ui_launcher_create_pages_locked(), SYSTEM_UI_TAG,
                        "create launcher pages failed");

    /* The shared app page is an overlay above the tileview, not another tile. */
    s_ui.app_tile = lv_obj_create(s_ui.home_screen);
    ESP_RETURN_ON_FALSE(s_ui.app_tile != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create app tile failed");
    lv_obj_set_size(s_ui.app_tile, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(s_ui.app_tile, 0, 0);
    lv_obj_set_style_bg_color(s_ui.app_tile, system_ui_color(SYSTEM_UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_ui.app_tile, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ui.app_tile, 0, 0);
    lv_obj_set_style_pad_all(s_ui.app_tile, 0, 0);
    lv_obj_clear_flag(s_ui.app_tile, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_ui.app_tile, LV_OBJ_FLAG_HIDDEN);

    s_ui.chat_tile = lv_obj_create(s_ui.app_tile);
    ESP_RETURN_ON_FALSE(s_ui.chat_tile != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create chat app page failed");
    lv_obj_set_size(s_ui.chat_tile, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(s_ui.chat_tile, 0, 0);
    lv_obj_set_style_bg_color(s_ui.chat_tile, system_ui_color(SYSTEM_UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_ui.chat_tile, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ui.chat_tile, 0, 0);
    lv_obj_set_style_pad_all(s_ui.chat_tile, 0, 0);
    lv_obj_clear_flag(s_ui.chat_tile, LV_OBJ_FLAG_SCROLLABLE);
    system_ui_apply_font(s_ui.chat_tile);
    ESP_RETURN_ON_ERROR(system_ui_chat_create_locked(s_ui.chat_tile), SYSTEM_UI_TAG, "create chat page failed");

    lv_obj_remove_flag(s_ui.home_tile, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_ui.app_tile, LV_OBJ_FLAG_HIDDEN);
    system_ui_load_screen_locked(s_ui.home_screen);
    return ESP_OK;
}

esp_err_t system_ui_show_home(void)
{
    ESP_RETURN_ON_FALSE(s_ui.started && s_ui.home_screen, ESP_ERR_INVALID_STATE,
                        SYSTEM_UI_TAG, "runtime not started");
    ESP_RETURN_ON_FALSE(!display_service_has_exclusive_session(), ESP_ERR_INVALID_STATE,
                        SYSTEM_UI_TAG, "exclusive display session active");
    ESP_RETURN_ON_ERROR(system_ui_lock(), SYSTEM_UI_TAG, "lock failed");
    if (s_ui.app_tile) {
        lv_obj_add_flag(s_ui.app_tile, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_ui.tileview && s_ui.home_tile) {
        lv_tileview_set_tile(s_ui.tileview, s_ui.home_tile, LV_ANIM_OFF);
    }
    system_ui_load_screen_locked(s_ui.home_screen);
    system_ui_unlock();
    return ESP_OK;
}

esp_err_t system_ui_show_chat(void)
{
    ESP_RETURN_ON_FALSE(s_ui.started && s_ui.chat_tile, ESP_ERR_INVALID_STATE,
                        SYSTEM_UI_TAG, "chat page not ready");
    ESP_RETURN_ON_FALSE(!display_service_has_exclusive_session(), ESP_ERR_INVALID_STATE,
                        SYSTEM_UI_TAG, "exclusive display session active");
    ESP_RETURN_ON_ERROR(system_ui_lock(), SYSTEM_UI_TAG, "lock failed");
    system_ui_chat_close_input_locked();
    if (s_ui.app_tile) {
        lv_obj_remove_flag(s_ui.app_tile, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_ui.chat_tile) {
        lv_obj_remove_flag(s_ui.chat_tile, LV_OBJ_FLAG_HIDDEN);
    }
    system_ui_unlock();
    return ESP_OK;
}

esp_err_t system_ui_reload_home(void)
{
    ESP_RETURN_ON_FALSE(s_ui.started, ESP_ERR_INVALID_STATE,
                        SYSTEM_UI_TAG, "runtime not started");
    ESP_RETURN_ON_ERROR(system_ui_lock(), SYSTEM_UI_TAG, "lock failed");
    if (!s_ui.started) {
        system_ui_unlock();
        ESP_LOGE(SYSTEM_UI_TAG, "runtime stopped before home reload");
        return ESP_ERR_INVALID_STATE;
    }
    if (display_service_has_exclusive_session()) {
        /* Keep the current default screen valid until the exclusive owner releases it. */
        s_ui.home_reload_pending = true;
        system_ui_unlock();
        ESP_LOGI(SYSTEM_UI_TAG, "home reload deferred until exclusive display exits");
        return ESP_OK;
    }
    s_ui.home_reload_pending = false;
    system_ui_delete_home_locked();
    esp_err_t err = system_ui_create_home_locked();
    if (err == ESP_OK) {
        display_service_set_default_screen_locked(s_ui.home_screen);
    } else {
        system_ui_delete_home_locked();
        display_service_set_default_screen_locked(NULL);
    }
    system_ui_unlock();
    return err;
}

void system_ui_delete_home_locked(void)
{
    if (s_ui.home_clock_timer) {
        lv_timer_delete(s_ui.home_clock_timer);
        s_ui.home_clock_timer = NULL;
    }
    if (s_ui.home_screen) {
        lv_obj_delete(s_ui.home_screen);
    }
    system_ui_chat_delete_locked();
    system_ui_launcher_delete_locked();
    s_ui.home_screen = NULL;
    s_ui.home_tile = NULL;
    s_ui.tileview = NULL;
    s_ui.app_tile = NULL;
    s_ui.home_grid = NULL;
    s_ui.launcher_first_tile = NULL;
    s_ui.chat_tile = NULL;
    s_ui.status_label = NULL;
    s_ui.time_label = NULL;
    s_ui.date_label = NULL;
}

esp_err_t system_ui_set_network_status(bool sta_connected, const char *ap_ssid)
{
    system_ui_work_event_t event = {
        .type = SYSTEM_UI_WORK_EVENT_NETWORK_STATUS,
    };

    /* Network callbacks run from the system event task, so keep this path non-blocking and let the UI event task take the LVGL lock. */
    ESP_RETURN_ON_FALSE(s_ui.started, ESP_ERR_INVALID_STATE, SYSTEM_UI_TAG, "runtime not started");
    event.generation = s_ui.generation;
    event.network_status.sta_connected = sta_connected;
    strlcpy(event.network_status.ap_ssid, ap_ssid ? ap_ssid : "", sizeof(event.network_status.ap_ssid));
    return system_ui_post_work_event(&event, pdMS_TO_TICKS(100));
}
