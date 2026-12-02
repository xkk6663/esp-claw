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

#define VOLUME_ROOT_W 88
#define VOLUME_ROOT_H 300
#define VOLUME_HIT_W 52
#define VOLUME_HIT_H 200
#define VOLUME_HIT_Y 88
#define VOLUME_TRACK_X 23
#define VOLUME_TRACK_Y 10
#define VOLUME_TRACK_W 6
#define VOLUME_TRACK_H 180
#define VOLUME_KNOB_SIZE 22
#define VOLUME_EDGE_MARGIN 8
#define VOLUME_HIDE_MS 1200
#define VOLUME_ANIM_MS 160

static void system_ui_volume_apply_locked(int percent, bool notify);
static void system_ui_volume_schedule_hide_locked(void);

static void system_ui_volume_anim_exec(void *obj, int32_t value)
{
    lv_obj_set_x((lv_obj_t *)obj, value);
}

static void system_ui_volume_anim_ready(lv_anim_t *anim)
{
    (void)anim;
    if (!s_ui.volume_visible && s_ui.volume_root) {
        lv_obj_add_flag(s_ui.volume_root, LV_OBJ_FLAG_HIDDEN);
    }
}

static void system_ui_volume_animate_x_locked(int32_t target_x)
{
    lv_anim_t anim;
    int32_t current_x;

    if (!s_ui.volume_root) {
        return;
    }
    current_x = lv_obj_get_x(s_ui.volume_root);
    lv_anim_delete(s_ui.volume_root, NULL);
    if (current_x == target_x) {
        if (!s_ui.volume_visible) {
            lv_obj_add_flag(s_ui.volume_root, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }

    lv_anim_init(&anim);
    lv_anim_set_var(&anim, s_ui.volume_root);
    lv_anim_set_values(&anim, current_x, target_x);
    lv_anim_set_time(&anim, VOLUME_ANIM_MS);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&anim, system_ui_volume_anim_exec);
    lv_anim_set_ready_cb(&anim, system_ui_volume_anim_ready);
    (void)lv_anim_start(&anim);
}

static void system_ui_volume_hide_animated_locked(void)
{
    if (!s_ui.volume_root) {
        return;
    }
    s_ui.volume_visible = false;
    system_ui_volume_animate_x_locked((int32_t)s_ui.width);
}

static void system_ui_volume_hide_timer_cb(lv_timer_t *timer)
{
    if (s_ui.volume_dragging) {
        return;
    }
    lv_timer_pause(timer);
    system_ui_volume_hide_animated_locked();
}

static void system_ui_volume_schedule_hide_locked(void)
{
    if (!s_ui.volume_hide_timer) {
        return;
    }
    lv_timer_reset(s_ui.volume_hide_timer);
    if (s_ui.volume_dragging) {
        return;
    }
    lv_timer_resume(s_ui.volume_hide_timer);
}

static int system_ui_volume_percent_from_touch(void)
{
    lv_indev_t *indev = lv_indev_active();
    lv_point_t point = {0};
    lv_area_t coords;
    int32_t top;
    int32_t bottom;
    int32_t percent;

    if (!indev || !s_ui.volume_hit) {
        return -1;
    }
    lv_indev_get_point(indev, &point);
    lv_obj_get_coords(s_ui.volume_hit, &coords);
    top = coords.y1 + VOLUME_TRACK_Y;
    bottom = top + VOLUME_TRACK_H;
    if (point.y <= top) {
        return 100;
    }
    if (point.y >= bottom) {
        return 0;
    }
    percent = (bottom - point.y) * 100 / VOLUME_TRACK_H;
    return (int)system_ui_clamp_i32(percent, 0, 100);
}

static void system_ui_volume_hit_event_cb(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    int percent;

    if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
        s_ui.volume_dragging = true;
        if (s_ui.volume_hide_timer) {
            lv_timer_pause(s_ui.volume_hide_timer);
        }
        percent = system_ui_volume_percent_from_touch();
        if (percent >= 0) {
            system_ui_volume_apply_locked(percent, true);
            system_ui_volume_schedule_hide_locked();
        }
    } else if (code == LV_EVENT_RELEASED) {
        percent = system_ui_volume_percent_from_touch();
        if (percent >= 0) {
            system_ui_volume_apply_locked(percent, true);
        }
        s_ui.volume_dragging = false;
        system_ui_volume_schedule_hide_locked();
    } else if (code == LV_EVENT_PRESS_LOST) {
        s_ui.volume_dragging = false;
        system_ui_volume_schedule_hide_locked();
    }
}

static void system_ui_volume_apply_locked(int percent, bool notify)
{
    int32_t fill_h;
    int32_t knob_y;
    bool changed;

    if (!s_ui.volume_root) {
        return;
    }
    percent = (int)system_ui_clamp_i32(percent, 0, 100);
    changed = s_ui.volume_percent != percent;
    s_ui.volume_percent = percent;

    fill_h = (VOLUME_TRACK_H * percent) / 100;
    lv_obj_set_y(s_ui.volume_fill, VOLUME_TRACK_Y + VOLUME_TRACK_H - fill_h);
    lv_obj_set_height(s_ui.volume_fill, fill_h);
    if (fill_h > 0) {
        lv_obj_remove_flag(s_ui.volume_fill, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_ui.volume_fill, LV_OBJ_FLAG_HIDDEN);
    }

    knob_y = VOLUME_TRACK_Y + VOLUME_TRACK_H -
             (VOLUME_TRACK_H * percent) / 100 - VOLUME_KNOB_SIZE / 2;
    lv_obj_set_y(s_ui.volume_knob, knob_y);
    lv_label_set_text_fmt(s_ui.volume_value_label, "%d%%", percent);

    if (notify && changed && s_ui.volume_ops_set && s_ui.volume_ops.set) {
        esp_err_t err = s_ui.volume_ops.set(percent);
        if (err != ESP_OK) {
            ESP_LOGW(SYSTEM_UI_TAG, "set volume %d%% failed: %s", percent, esp_err_to_name(err));
        }
    }
}

esp_err_t system_ui_create_volume_locked(void)
{
    lv_obj_t *title;

    s_ui.volume_root = lv_obj_create(lv_layer_top());
    ESP_RETURN_ON_FALSE(s_ui.volume_root != NULL, ESP_ERR_NO_MEM,
                        SYSTEM_UI_TAG, "create volume overlay failed");
    lv_obj_set_size(s_ui.volume_root, VOLUME_ROOT_W, VOLUME_ROOT_H);
    lv_obj_set_pos(s_ui.volume_root, (int32_t)s_ui.width,
                   (int32_t)((s_ui.height - VOLUME_ROOT_H) / 2));
    lv_obj_set_style_radius(s_ui.volume_root, 18, 0);
    lv_obj_set_style_bg_color(s_ui.volume_root, system_ui_color(SYSTEM_UI_COLOR_PANEL), 0);
    lv_obj_set_style_bg_opa(s_ui.volume_root, LV_OPA_90, 0);
    lv_obj_set_style_border_color(s_ui.volume_root, system_ui_color(SYSTEM_UI_COLOR_LINE), 0);
    lv_obj_set_style_border_width(s_ui.volume_root, 1, 0);
    lv_obj_set_style_pad_all(s_ui.volume_root, 0, 0);
    lv_obj_remove_flag(s_ui.volume_root, LV_OBJ_FLAG_SCROLLABLE);
    system_ui_apply_font(s_ui.volume_root);

    title = lv_label_create(s_ui.volume_root);
    ESP_RETURN_ON_FALSE(title != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create volume title failed");
    lv_label_set_text(title, "音量");
    lv_obj_set_style_text_color(title, system_ui_color(SYSTEM_UI_COLOR_MUTED), 0);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    system_ui_apply_font(title);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 12);

    s_ui.volume_value_label = lv_label_create(s_ui.volume_root);
    ESP_RETURN_ON_FALSE(s_ui.volume_value_label != NULL, ESP_ERR_NO_MEM,
                        SYSTEM_UI_TAG, "create volume value failed");
    lv_label_set_text(s_ui.volume_value_label, "80%");
    lv_obj_set_style_text_color(s_ui.volume_value_label, system_ui_color(SYSTEM_UI_COLOR_TEXT), 0);
    lv_obj_set_style_text_align(s_ui.volume_value_label, LV_TEXT_ALIGN_CENTER, 0);
    system_ui_apply_font(s_ui.volume_value_label);
    lv_obj_align(s_ui.volume_value_label, LV_ALIGN_TOP_MID, 0, 40);

    s_ui.volume_hit = lv_obj_create(s_ui.volume_root);
    ESP_RETURN_ON_FALSE(s_ui.volume_hit != NULL, ESP_ERR_NO_MEM,
                        SYSTEM_UI_TAG, "create volume touch area failed");
    lv_obj_set_size(s_ui.volume_hit, VOLUME_HIT_W, VOLUME_HIT_H);
    lv_obj_align(s_ui.volume_hit, LV_ALIGN_TOP_MID, 0, VOLUME_HIT_Y);
    lv_obj_set_style_bg_opa(s_ui.volume_hit, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ui.volume_hit, 0, 0);
    lv_obj_set_style_pad_all(s_ui.volume_hit, 0, 0);
    lv_obj_add_flag(s_ui.volume_hit, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_ui.volume_hit, LV_OBJ_FLAG_SCROLLABLE);

    s_ui.volume_track = lv_obj_create(s_ui.volume_hit);
    ESP_RETURN_ON_FALSE(s_ui.volume_track != NULL, ESP_ERR_NO_MEM,
                        SYSTEM_UI_TAG, "create volume track failed");
    lv_obj_set_size(s_ui.volume_track, VOLUME_TRACK_W, VOLUME_TRACK_H);
    lv_obj_set_pos(s_ui.volume_track, VOLUME_TRACK_X, VOLUME_TRACK_Y);
    lv_obj_set_style_radius(s_ui.volume_track, VOLUME_TRACK_W / 2, 0);
    lv_obj_set_style_bg_color(s_ui.volume_track, system_ui_color(SYSTEM_UI_COLOR_LINE), 0);
    lv_obj_set_style_bg_opa(s_ui.volume_track, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ui.volume_track, 0, 0);
    lv_obj_remove_flag(s_ui.volume_track, LV_OBJ_FLAG_CLICKABLE);

    s_ui.volume_fill = lv_obj_create(s_ui.volume_hit);
    ESP_RETURN_ON_FALSE(s_ui.volume_fill != NULL, ESP_ERR_NO_MEM,
                        SYSTEM_UI_TAG, "create volume fill failed");
    lv_obj_set_size(s_ui.volume_fill, VOLUME_TRACK_W, 0);
    lv_obj_set_pos(s_ui.volume_fill, VOLUME_TRACK_X, VOLUME_TRACK_Y + VOLUME_TRACK_H);
    lv_obj_set_style_radius(s_ui.volume_fill, VOLUME_TRACK_W / 2, 0);
    lv_obj_set_style_bg_color(s_ui.volume_fill, system_ui_color(SYSTEM_UI_COLOR_TEXT), 0);
    lv_obj_set_style_bg_opa(s_ui.volume_fill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ui.volume_fill, 0, 0);
    lv_obj_remove_flag(s_ui.volume_fill, LV_OBJ_FLAG_CLICKABLE);

    s_ui.volume_knob = lv_obj_create(s_ui.volume_hit);
    ESP_RETURN_ON_FALSE(s_ui.volume_knob != NULL, ESP_ERR_NO_MEM,
                        SYSTEM_UI_TAG, "create volume knob failed");
    lv_obj_set_size(s_ui.volume_knob, VOLUME_KNOB_SIZE, VOLUME_KNOB_SIZE);
    lv_obj_set_pos(s_ui.volume_knob, (VOLUME_HIT_W - VOLUME_KNOB_SIZE) / 2,
                   VOLUME_TRACK_Y + VOLUME_TRACK_H - VOLUME_KNOB_SIZE / 2);
    lv_obj_set_style_radius(s_ui.volume_knob, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_ui.volume_knob, system_ui_color(SYSTEM_UI_COLOR_TEXT), 0);
    lv_obj_set_style_bg_opa(s_ui.volume_knob, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ui.volume_knob, 0, 0);
    lv_obj_remove_flag(s_ui.volume_knob, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_add_event_cb(s_ui.volume_hit, system_ui_volume_hit_event_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_ui.volume_hit, system_ui_volume_hit_event_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_ui.volume_hit, system_ui_volume_hit_event_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_ui.volume_hit, system_ui_volume_hit_event_cb, LV_EVENT_PRESS_LOST, NULL);

    s_ui.volume_hide_timer = lv_timer_create(system_ui_volume_hide_timer_cb, VOLUME_HIDE_MS, NULL);
    ESP_RETURN_ON_FALSE(s_ui.volume_hide_timer != NULL, ESP_ERR_NO_MEM,
                        SYSTEM_UI_TAG, "create volume hide timer failed");
    lv_timer_pause(s_ui.volume_hide_timer);

    lv_obj_add_flag(s_ui.volume_root, LV_OBJ_FLAG_HIDDEN);
    s_ui.volume_percent = -1;
    system_ui_volume_apply_locked(80, false);
    return ESP_OK;
}

void system_ui_volume_hide_immediate_locked(void)
{
    if (!s_ui.volume_root) {
        return;
    }
    lv_anim_delete(s_ui.volume_root, NULL);
    lv_obj_add_flag(s_ui.volume_root, LV_OBJ_FLAG_HIDDEN);
    s_ui.volume_visible = false;
    s_ui.volume_dragging = false;
    if (s_ui.volume_hide_timer) {
        lv_timer_pause(s_ui.volume_hide_timer);
    }
}

void system_ui_delete_volume_locked(void)
{
    if (s_ui.volume_hide_timer) {
        lv_timer_delete(s_ui.volume_hide_timer);
        s_ui.volume_hide_timer = NULL;
    }
    if (s_ui.volume_root) {
        lv_anim_delete(s_ui.volume_root, NULL);
        lv_obj_delete(s_ui.volume_root);
        s_ui.volume_root = NULL;
    }
    s_ui.volume_hit = NULL;
    s_ui.volume_track = NULL;
    s_ui.volume_fill = NULL;
    s_ui.volume_knob = NULL;
    s_ui.volume_value_label = NULL;
    s_ui.volume_visible = false;
    s_ui.volume_dragging = false;
    s_ui.volume_percent = -1;
}

esp_err_t system_ui_volume_show_locked(int percent)
{
    int32_t target_x;

    if (!s_ui.volume_root) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!system_ui_system_overlay_allowed()) {
        return ESP_ERR_INVALID_STATE;
    }

    percent = (int)system_ui_clamp_i32(percent, 0, 100);
    target_x = (int32_t)s_ui.width - VOLUME_ROOT_W - VOLUME_EDGE_MARGIN;
    if (target_x < 0) {
        target_x = 0;
    }

    if (!s_ui.volume_visible) {
        lv_obj_set_x(s_ui.volume_root, (int32_t)s_ui.width);
    }
    lv_obj_remove_flag(s_ui.volume_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_y(s_ui.volume_root, (int32_t)((s_ui.height - VOLUME_ROOT_H) / 2));
    system_ui_volume_apply_locked(percent, false);
    s_ui.volume_visible = true;
    system_ui_volume_animate_x_locked(target_x);
    system_ui_volume_schedule_hide_locked();
    return ESP_OK;
}
