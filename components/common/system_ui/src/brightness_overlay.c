/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_ui_private.h"

#include <stdbool.h>
#include <stdint.h>

#include "esp_check.h"
#include "esp_log.h"

#define BRIGHTNESS_ROOT_W 88
#define BRIGHTNESS_ROOT_H 300
#define BRIGHTNESS_HIT_W 52
#define BRIGHTNESS_HIT_H 200
#define BRIGHTNESS_HIT_Y 88
#define BRIGHTNESS_TRACK_X 23
#define BRIGHTNESS_TRACK_Y 10
#define BRIGHTNESS_TRACK_W 6
#define BRIGHTNESS_TRACK_H 180
#define BRIGHTNESS_KNOB_SIZE 22
#define BRIGHTNESS_EDGE_MARGIN 8
#define BRIGHTNESS_HIDE_MS 1200
#define BRIGHTNESS_ANIM_MS 160

static void system_ui_brightness_apply_locked(int percent, bool notify);
static void system_ui_brightness_schedule_hide_locked(void);

static void system_ui_brightness_anim_exec(void *obj, int32_t value)
{
    lv_obj_set_x((lv_obj_t *)obj, value);
}

static void system_ui_brightness_anim_ready(lv_anim_t *anim)
{
    (void)anim;
    if (!s_ui.brightness_visible && s_ui.brightness_root) {
        lv_obj_add_flag(s_ui.brightness_root, LV_OBJ_FLAG_HIDDEN);
    }
}

static void system_ui_brightness_animate_x_locked(int32_t target_x)
{
    lv_anim_t anim;
    int32_t current_x;

    if (!s_ui.brightness_root) {
        return;
    }
    current_x = lv_obj_get_x(s_ui.brightness_root);
    lv_anim_delete(s_ui.brightness_root, NULL);
    if (current_x == target_x) {
        if (!s_ui.brightness_visible) {
            lv_obj_add_flag(s_ui.brightness_root, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }

    lv_anim_init(&anim);
    lv_anim_set_var(&anim, s_ui.brightness_root);
    lv_anim_set_values(&anim, current_x, target_x);
    lv_anim_set_time(&anim, BRIGHTNESS_ANIM_MS);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&anim, system_ui_brightness_anim_exec);
    lv_anim_set_ready_cb(&anim, system_ui_brightness_anim_ready);
    (void)lv_anim_start(&anim);
}

static void system_ui_brightness_hide_animated_locked(void)
{
    if (!s_ui.brightness_root) {
        return;
    }
    s_ui.brightness_visible = false;
    system_ui_brightness_animate_x_locked(-BRIGHTNESS_ROOT_W);
}

static void system_ui_brightness_hide_timer_cb(lv_timer_t *timer)
{
    if (s_ui.brightness_dragging) {
        return;
    }
    lv_timer_pause(timer);
    system_ui_brightness_hide_animated_locked();
}

static void system_ui_brightness_schedule_hide_locked(void)
{
    if (!s_ui.brightness_hide_timer) {
        return;
    }
    lv_timer_reset(s_ui.brightness_hide_timer);
    if (s_ui.brightness_dragging) {
        return;
    }
    lv_timer_resume(s_ui.brightness_hide_timer);
}

static int system_ui_brightness_percent_from_touch(void)
{
    lv_indev_t *indev = lv_indev_active();
    lv_point_t point = {0};
    lv_area_t coords;
    int32_t top;
    int32_t bottom;
    int32_t percent;

    if (!indev || !s_ui.brightness_hit) {
        return -1;
    }
    lv_indev_get_point(indev, &point);
    lv_obj_get_coords(s_ui.brightness_hit, &coords);
    top = coords.y1 + BRIGHTNESS_TRACK_Y;
    bottom = top + BRIGHTNESS_TRACK_H;
    if (point.y <= top) {
        return 100;
    }
    if (point.y >= bottom) {
        return 0;
    }
    percent = (bottom - point.y) * 100 / BRIGHTNESS_TRACK_H;
    return (int)system_ui_clamp_i32(percent, 0, 100);
}

static void system_ui_brightness_hit_event_cb(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    int percent;

    if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
        s_ui.brightness_dragging = true;
        if (s_ui.brightness_hide_timer) {
            lv_timer_pause(s_ui.brightness_hide_timer);
        }
        percent = system_ui_brightness_percent_from_touch();
        if (percent >= 0) {
            system_ui_brightness_apply_locked(percent, true);
            system_ui_brightness_schedule_hide_locked();
        }
    } else if (code == LV_EVENT_RELEASED) {
        percent = system_ui_brightness_percent_from_touch();
        if (percent >= 0) {
            system_ui_brightness_apply_locked(percent, true);
        }
        s_ui.brightness_dragging = false;
        system_ui_brightness_schedule_hide_locked();
    } else if (code == LV_EVENT_PRESS_LOST) {
        s_ui.brightness_dragging = false;
        system_ui_brightness_schedule_hide_locked();
    }
}

static void system_ui_brightness_apply_locked(int percent, bool notify)
{
    int32_t fill_h;
    int32_t knob_y;

    (void)notify;
    if (!s_ui.brightness_root) {
        return;
    }
    percent = (int)system_ui_clamp_i32(percent, 0, 100);
    s_ui.brightness_percent = percent;

    fill_h = (BRIGHTNESS_TRACK_H * percent) / 100;
    lv_obj_set_y(s_ui.brightness_fill, BRIGHTNESS_TRACK_Y + BRIGHTNESS_TRACK_H - fill_h);
    lv_obj_set_height(s_ui.brightness_fill, fill_h);
    if (fill_h > 0) {
        lv_obj_remove_flag(s_ui.brightness_fill, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_ui.brightness_fill, LV_OBJ_FLAG_HIDDEN);
    }

    knob_y = BRIGHTNESS_TRACK_Y + BRIGHTNESS_TRACK_H -
             (BRIGHTNESS_TRACK_H * percent) / 100 - BRIGHTNESS_KNOB_SIZE / 2;
    lv_obj_set_y(s_ui.brightness_knob, knob_y);
    lv_label_set_text_fmt(s_ui.brightness_value_label, "%d%%", percent);

    if (s_ui.brightness_dim) {
        lv_opa_t dim_opa = (lv_opa_t)((100 - percent) * 255 / 100);
        lv_obj_set_style_bg_opa(s_ui.brightness_dim, dim_opa, 0);
        if (dim_opa == LV_OPA_TRANSP) {
            lv_obj_add_flag(s_ui.brightness_dim, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(s_ui.brightness_dim, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

esp_err_t system_ui_create_brightness_locked(void)
{
    lv_obj_t *title;

    /* The dim layer is created first, then pushed to the bottom of the top
     * layer so the volume HUD and the brightness HUD stay crisp above it. */
    s_ui.brightness_dim = lv_obj_create(lv_layer_top());
    ESP_RETURN_ON_FALSE(s_ui.brightness_dim != NULL, ESP_ERR_NO_MEM,
                        SYSTEM_UI_TAG, "create brightness dim failed");
    lv_obj_set_size(s_ui.brightness_dim, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(s_ui.brightness_dim, 0, 0);
    lv_obj_set_style_bg_color(s_ui.brightness_dim, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_ui.brightness_dim, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ui.brightness_dim, 0, 0);
    lv_obj_set_style_pad_all(s_ui.brightness_dim, 0, 0);
    lv_obj_clear_flag(s_ui.brightness_dim, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_ui.brightness_dim, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_ui.brightness_dim, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_to_index(s_ui.brightness_dim, 0);

    s_ui.brightness_root = lv_obj_create(lv_layer_top());
    ESP_RETURN_ON_FALSE(s_ui.brightness_root != NULL, ESP_ERR_NO_MEM,
                        SYSTEM_UI_TAG, "create brightness overlay failed");
    lv_obj_set_size(s_ui.brightness_root, BRIGHTNESS_ROOT_W, BRIGHTNESS_ROOT_H);
    lv_obj_set_pos(s_ui.brightness_root, -BRIGHTNESS_ROOT_W,
                   (int32_t)((s_ui.height - BRIGHTNESS_ROOT_H) / 2));
    lv_obj_set_style_radius(s_ui.brightness_root, 18, 0);
    lv_obj_set_style_bg_color(s_ui.brightness_root, system_ui_color(SYSTEM_UI_COLOR_PANEL), 0);
    lv_obj_set_style_bg_opa(s_ui.brightness_root, LV_OPA_90, 0);
    lv_obj_set_style_border_color(s_ui.brightness_root, system_ui_color(SYSTEM_UI_COLOR_LINE), 0);
    lv_obj_set_style_border_width(s_ui.brightness_root, 1, 0);
    lv_obj_set_style_pad_all(s_ui.brightness_root, 0, 0);
    lv_obj_remove_flag(s_ui.brightness_root, LV_OBJ_FLAG_SCROLLABLE);
    system_ui_apply_font(s_ui.brightness_root);

    title = lv_label_create(s_ui.brightness_root);
    ESP_RETURN_ON_FALSE(title != NULL, ESP_ERR_NO_MEM,
                        SYSTEM_UI_TAG, "create brightness title failed");
    lv_label_set_text(title, "亮度");
    lv_obj_set_style_text_color(title, system_ui_color(SYSTEM_UI_COLOR_MUTED), 0);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    system_ui_apply_font(title);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 12);

    s_ui.brightness_value_label = lv_label_create(s_ui.brightness_root);
    ESP_RETURN_ON_FALSE(s_ui.brightness_value_label != NULL, ESP_ERR_NO_MEM,
                        SYSTEM_UI_TAG, "create brightness value failed");
    lv_label_set_text(s_ui.brightness_value_label, "100%");
    lv_obj_set_style_text_color(s_ui.brightness_value_label, system_ui_color(SYSTEM_UI_COLOR_TEXT), 0);
    lv_obj_set_style_text_align(s_ui.brightness_value_label, LV_TEXT_ALIGN_CENTER, 0);
    system_ui_apply_font(s_ui.brightness_value_label);
    lv_obj_align(s_ui.brightness_value_label, LV_ALIGN_TOP_MID, 0, 40);

    s_ui.brightness_hit = lv_obj_create(s_ui.brightness_root);
    ESP_RETURN_ON_FALSE(s_ui.brightness_hit != NULL, ESP_ERR_NO_MEM,
                        SYSTEM_UI_TAG, "create brightness touch area failed");
    lv_obj_set_size(s_ui.brightness_hit, BRIGHTNESS_HIT_W, BRIGHTNESS_HIT_H);
    lv_obj_align(s_ui.brightness_hit, LV_ALIGN_TOP_MID, 0, BRIGHTNESS_HIT_Y);
    lv_obj_set_style_bg_opa(s_ui.brightness_hit, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ui.brightness_hit, 0, 0);
    lv_obj_set_style_pad_all(s_ui.brightness_hit, 0, 0);
    lv_obj_add_flag(s_ui.brightness_hit, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_ui.brightness_hit, LV_OBJ_FLAG_SCROLLABLE);

    s_ui.brightness_track = lv_obj_create(s_ui.brightness_hit);
    ESP_RETURN_ON_FALSE(s_ui.brightness_track != NULL, ESP_ERR_NO_MEM,
                        SYSTEM_UI_TAG, "create brightness track failed");
    lv_obj_set_size(s_ui.brightness_track, BRIGHTNESS_TRACK_W, BRIGHTNESS_TRACK_H);
    lv_obj_set_pos(s_ui.brightness_track, BRIGHTNESS_TRACK_X, BRIGHTNESS_TRACK_Y);
    lv_obj_set_style_radius(s_ui.brightness_track, BRIGHTNESS_TRACK_W / 2, 0);
    lv_obj_set_style_bg_color(s_ui.brightness_track, system_ui_color(SYSTEM_UI_COLOR_LINE), 0);
    lv_obj_set_style_bg_opa(s_ui.brightness_track, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ui.brightness_track, 0, 0);
    lv_obj_remove_flag(s_ui.brightness_track, LV_OBJ_FLAG_CLICKABLE);

    s_ui.brightness_fill = lv_obj_create(s_ui.brightness_hit);
    ESP_RETURN_ON_FALSE(s_ui.brightness_fill != NULL, ESP_ERR_NO_MEM,
                        SYSTEM_UI_TAG, "create brightness fill failed");
    lv_obj_set_size(s_ui.brightness_fill, BRIGHTNESS_TRACK_W, BRIGHTNESS_TRACK_H);
    lv_obj_set_pos(s_ui.brightness_fill, BRIGHTNESS_TRACK_X, BRIGHTNESS_TRACK_Y);
    lv_obj_set_style_radius(s_ui.brightness_fill, BRIGHTNESS_TRACK_W / 2, 0);
    lv_obj_set_style_bg_color(s_ui.brightness_fill, system_ui_color(SYSTEM_UI_COLOR_TEXT), 0);
    lv_obj_set_style_bg_opa(s_ui.brightness_fill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ui.brightness_fill, 0, 0);
    lv_obj_remove_flag(s_ui.brightness_fill, LV_OBJ_FLAG_CLICKABLE);

    s_ui.brightness_knob = lv_obj_create(s_ui.brightness_hit);
    ESP_RETURN_ON_FALSE(s_ui.brightness_knob != NULL, ESP_ERR_NO_MEM,
                        SYSTEM_UI_TAG, "create brightness knob failed");
    lv_obj_set_size(s_ui.brightness_knob, BRIGHTNESS_KNOB_SIZE, BRIGHTNESS_KNOB_SIZE);
    lv_obj_set_pos(s_ui.brightness_knob, (BRIGHTNESS_HIT_W - BRIGHTNESS_KNOB_SIZE) / 2,
                   BRIGHTNESS_TRACK_Y + BRIGHTNESS_TRACK_H - BRIGHTNESS_KNOB_SIZE / 2);
    lv_obj_set_style_radius(s_ui.brightness_knob, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_ui.brightness_knob, system_ui_color(SYSTEM_UI_COLOR_TEXT), 0);
    lv_obj_set_style_bg_opa(s_ui.brightness_knob, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ui.brightness_knob, 0, 0);
    lv_obj_remove_flag(s_ui.brightness_knob, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_add_event_cb(s_ui.brightness_hit, system_ui_brightness_hit_event_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_ui.brightness_hit, system_ui_brightness_hit_event_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_ui.brightness_hit, system_ui_brightness_hit_event_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_ui.brightness_hit, system_ui_brightness_hit_event_cb, LV_EVENT_PRESS_LOST, NULL);

    s_ui.brightness_hide_timer = lv_timer_create(system_ui_brightness_hide_timer_cb,
                                                 BRIGHTNESS_HIDE_MS, NULL);
    ESP_RETURN_ON_FALSE(s_ui.brightness_hide_timer != NULL, ESP_ERR_NO_MEM,
                        SYSTEM_UI_TAG, "create brightness hide timer failed");
    lv_timer_pause(s_ui.brightness_hide_timer);

    lv_obj_add_flag(s_ui.brightness_root, LV_OBJ_FLAG_HIDDEN);
    s_ui.brightness_percent = -1;
    system_ui_brightness_apply_locked(100, false);
    return ESP_OK;
}

void system_ui_brightness_hide_immediate_locked(void)
{
    if (!s_ui.brightness_root) {
        return;
    }
    lv_anim_delete(s_ui.brightness_root, NULL);
    lv_obj_add_flag(s_ui.brightness_root, LV_OBJ_FLAG_HIDDEN);
    if (s_ui.brightness_dim) {
        lv_obj_add_flag(s_ui.brightness_dim, LV_OBJ_FLAG_HIDDEN);
    }
    s_ui.brightness_visible = false;
    s_ui.brightness_dragging = false;
    if (s_ui.brightness_hide_timer) {
        lv_timer_pause(s_ui.brightness_hide_timer);
    }
}

void system_ui_brightness_restore_dim_locked(void)
{
    if (!s_ui.brightness_root) {
        return;
    }
    system_ui_brightness_apply_locked(s_ui.brightness_percent, false);
}

void system_ui_delete_brightness_locked(void)
{
    if (s_ui.brightness_hide_timer) {
        lv_timer_delete(s_ui.brightness_hide_timer);
        s_ui.brightness_hide_timer = NULL;
    }
    if (s_ui.brightness_root) {
        lv_anim_delete(s_ui.brightness_root, NULL);
        lv_obj_delete(s_ui.brightness_root);
        s_ui.brightness_root = NULL;
    }
    if (s_ui.brightness_dim) {
        lv_obj_delete(s_ui.brightness_dim);
        s_ui.brightness_dim = NULL;
    }
    s_ui.brightness_hit = NULL;
    s_ui.brightness_track = NULL;
    s_ui.brightness_fill = NULL;
    s_ui.brightness_knob = NULL;
    s_ui.brightness_value_label = NULL;
    s_ui.brightness_visible = false;
    s_ui.brightness_dragging = false;
    s_ui.brightness_percent = 100;
}

esp_err_t system_ui_brightness_show_locked(int percent)
{
    int32_t target_x;

    if (!s_ui.brightness_root) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!system_ui_system_overlay_allowed()) {
        return ESP_ERR_INVALID_STATE;
    }

    if (percent < 0) {
        percent = s_ui.brightness_percent;
    }
    percent = (int)system_ui_clamp_i32(percent, 0, 100);
    target_x = BRIGHTNESS_EDGE_MARGIN;
    if (!s_ui.brightness_visible) {
        lv_obj_set_x(s_ui.brightness_root, -BRIGHTNESS_ROOT_W);
    }
    lv_obj_remove_flag(s_ui.brightness_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_y(s_ui.brightness_root, (int32_t)((s_ui.height - BRIGHTNESS_ROOT_H) / 2));
    system_ui_brightness_apply_locked(percent, false);
    s_ui.brightness_visible = true;
    system_ui_brightness_animate_x_locked(target_x);
    system_ui_brightness_schedule_hide_locked();
    return ESP_OK;
}

esp_err_t system_ui_show_brightness(int percent)
{
    ESP_RETURN_ON_FALSE(s_ui.started, ESP_ERR_INVALID_STATE,
                        SYSTEM_UI_TAG, "runtime not started");

    system_ui_work_event_t event = {
        .type = SYSTEM_UI_WORK_EVENT_BRIGHTNESS_SHOW,
        .generation = s_ui.generation,
    };
    event.brightness.percent = percent;
    return system_ui_post_work_event(&event, pdMS_TO_TICKS(100));
}

esp_err_t system_ui_get_brightness(int *out_percent)
{
    ESP_RETURN_ON_FALSE(out_percent != NULL, ESP_ERR_INVALID_ARG,
                        SYSTEM_UI_TAG, "brightness output missing");
    ESP_RETURN_ON_ERROR(system_ui_lock(), SYSTEM_UI_TAG, "lock failed");
    *out_percent = s_ui.brightness_percent;
    system_ui_unlock();
    return ESP_OK;
}
