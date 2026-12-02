/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_ui_private.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_log.h"

#define EMOJI_RELATIVE_PATH_MAX 160
#define EMOJI_FULL_PATH_MAX     (EMOJI_RELATIVE_PATH_MAX + 32)
#define EMOJI_NO_FRAME (-1)

typedef struct {
    const char *pattern;
    int first_frame;
    int last_frame;
    uint16_t interval_ms;
    int slow_frame;          /* absolute frame number inside this phase, or -1 */
    uint16_t slow_interval_ms;
} emoji_phase_t;

typedef struct {
    const char *name;
    emoji_phase_t intro;
    emoji_phase_t loop;
    emoji_phase_t outro;
} emoji_animation_t;

#define PHASE(pattern, first, last, interval) \
    { (pattern), (first), (last), (interval), EMOJI_NO_FRAME, 0 }

#define PHASE_SLOW(pattern, first, last, interval, slow, slow_interval) \
    { (pattern), (first), (last), (interval), (slow), (slow_interval) }

#define NO_PHASE { NULL, EMOJI_NO_FRAME, EMOJI_NO_FRAME, 0, EMOJI_NO_FRAME, 0 }

/* xiaoling-s31 emoji.json, translated into a compile-time table. Keeping it in
 * C avoids a JSON parser dependency and lets the player start without reading
 * a config file. Paths are relative to SYSTEM_UI_EMOJI_ROOT. */
static const emoji_animation_t s_animations[] = {
    {
        .name = "idle",
        .intro = NO_PHASE,
        .loop = PHASE_SLOW("idle/blink_%03d.png", 0, 4, 100, 0, 1000),
        .outro = NO_PHASE,
    },
    {
        .name = "wait",
        .intro = NO_PHASE,
        .loop = PHASE("wait/wait_%03d.png", 0, 7, 100),
        .outro = NO_PHASE,
    },
    {
        .name = "wakeup",
        .intro = PHASE("wakeup/wakeup_%03d.png", 0, 5, 100),
        .loop = PHASE_SLOW("wakeup/wakeup_%03d.png", 6, 20, 100, 6, 500),
        .outro = NO_PHASE,
    },
    {
        .name = "speaking",
        .intro = NO_PHASE,
        .loop = PHASE("speaking/speaking-%06d.png", 0, 15, 100),
        .outro = NO_PHASE,
    },
    {
        .name = "sad",
        .intro = PHASE("sad/sad_%03d.png", 0, 4, 100),
        .loop = PHASE("sad/sad_%03d.png", 5, 12, 100),
        .outro = NO_PHASE,
    },
};

typedef enum {
    EMOJI_PHASE_INTRO = 0,
    EMOJI_PHASE_LOOP,
    EMOJI_PHASE_OUTRO,
} emoji_phase_kind_t;

static lv_obj_t *s_emoji_image;
static lv_timer_t *s_emoji_timer;
static const emoji_animation_t *s_emoji_animation;
static const emoji_phase_t *s_emoji_phase;
static emoji_phase_kind_t s_emoji_phase_kind;
static int s_emoji_frame;
static int s_emoji_state = -1;
static char s_emoji_path[EMOJI_FULL_PATH_MAX];
static const char *s_emoji_root = SYSTEM_UI_EMOJI_ROOT;

static bool emoji_asset_root_exists(const char *fs_root)
{
    char probe[EMOJI_FULL_PATH_MAX];
    struct stat st = {0};

    snprintf(probe, sizeof(probe), "%s/idle/blink_000.png", fs_root);
    return stat(probe, &st) == 0 && st.st_size > 0;
}

static bool emoji_phase_valid(const emoji_phase_t *phase)
{
    return phase && phase->pattern && phase->first_frame >= 0 && phase->last_frame >= phase->first_frame;
}

static void emoji_format_frame(char *out, size_t out_size, const char *pattern, int frame)
{
    const char *percent = strchr(pattern, '%');
    int width = 0;
    const char *cursor;

    if (!percent) {
        snprintf(out, out_size, "%s", pattern);
        return;
    }

    cursor = percent + 1;
    while (*cursor >= '0' && *cursor <= '9') {
        width = width * 10 + (*cursor - '0');
        cursor++;
    }
    if (*cursor != 'd') {
        snprintf(out, out_size, "%s", pattern);
        return;
    }

    snprintf(out,
             out_size,
             "%.*s%0*d%s",
             (int)(percent - pattern),
             pattern,
             width,
             frame,
             cursor + 1);
}

static void emoji_set_frame_path_locked(void)
{
    char relative_path[EMOJI_RELATIVE_PATH_MAX];

    if (!s_emoji_image || !s_emoji_phase || !s_emoji_phase->pattern) {
        return;
    }

    emoji_format_frame(relative_path,
                       sizeof(relative_path),
                       s_emoji_phase->pattern,
                       s_emoji_frame);
    snprintf(s_emoji_path,
             sizeof(s_emoji_path),
             "%s/%s",
             s_emoji_root,
             relative_path);
    /* LVGL stores this pointer, so the buffer must outlive the timer callback. */
    lv_image_set_src(s_emoji_image, s_emoji_path);
}

static uint32_t emoji_current_interval_locked(void)
{
    if (!s_emoji_phase) {
        return 100;
    }
    if (s_emoji_phase->slow_frame >= 0 && s_emoji_frame == s_emoji_phase->slow_frame) {
        return s_emoji_phase->slow_interval_ms;
    }
    return s_emoji_phase->interval_ms;
}

static void emoji_apply_phase_locked(const emoji_phase_t *phase, emoji_phase_kind_t kind)
{
    if (!phase) {
        return;
    }
    s_emoji_phase = phase;
    s_emoji_phase_kind = kind;
    s_emoji_frame = phase->first_frame;
    emoji_set_frame_path_locked();
    if (s_emoji_timer) {
        lv_timer_set_period(s_emoji_timer, emoji_current_interval_locked());
        lv_timer_resume(s_emoji_timer);
    }
}

static const emoji_animation_t *emoji_find_animation(const char *name)
{
    for (size_t i = 0; i < sizeof(s_animations) / sizeof(s_animations[0]); i++) {
        if (strcmp(s_animations[i].name, name) == 0) {
            return &s_animations[i];
        }
    }
    return NULL;
}

static void emoji_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    if (!s_emoji_image || !lv_obj_is_visible(s_emoji_image)) {
        return;
    }
    if (!s_emoji_animation || !s_emoji_phase) {
        return;
    }

    if (s_emoji_frame < s_emoji_phase->last_frame) {
        s_emoji_frame++;
        emoji_set_frame_path_locked();
        lv_timer_set_period(timer, emoji_current_interval_locked());
        return;
    }

    if (s_emoji_phase_kind == EMOJI_PHASE_INTRO &&
            emoji_phase_valid(&s_emoji_animation->loop)) {
        emoji_apply_phase_locked(&s_emoji_animation->loop, EMOJI_PHASE_LOOP);
        return;
    }

    if (s_emoji_phase_kind == EMOJI_PHASE_LOOP &&
            emoji_phase_valid(&s_emoji_animation->loop)) {
        s_emoji_frame = s_emoji_animation->loop.first_frame;
        emoji_set_frame_path_locked();
        lv_timer_set_period(timer, emoji_current_interval_locked());
        return;
    }

    if (emoji_phase_valid(&s_emoji_animation->outro)) {
        emoji_apply_phase_locked(&s_emoji_animation->outro, EMOJI_PHASE_OUTRO);
        return;
    }

    if (emoji_phase_valid(&s_emoji_animation->loop)) {
        emoji_apply_phase_locked(&s_emoji_animation->loop, EMOJI_PHASE_LOOP);
    }
}

static esp_err_t emoji_play_locked(const char *name, int state)
{
    const emoji_animation_t *animation = emoji_find_animation(name);
    if (!animation) {
        ESP_LOGW(SYSTEM_UI_TAG, "emoji animation not found: %s", name ? name : "(null)");
        return ESP_ERR_NOT_FOUND;
    }

    s_emoji_animation = animation;
    s_emoji_state = state;

    if (emoji_phase_valid(&animation->intro)) {
        emoji_apply_phase_locked(&animation->intro, EMOJI_PHASE_INTRO);
    } else if (emoji_phase_valid(&animation->loop)) {
        emoji_apply_phase_locked(&animation->loop, EMOJI_PHASE_LOOP);
    } else {
        emoji_apply_phase_locked(&animation->outro, EMOJI_PHASE_OUTRO);
    }

    if (!s_emoji_timer) {
        s_emoji_timer = lv_timer_create(emoji_timer_cb, emoji_current_interval_locked(), NULL);
        if (!s_emoji_timer) {
            return ESP_ERR_NO_MEM;
        }
    }
    ESP_LOGD(SYSTEM_UI_TAG, "emoji state=%d animation=%s", state, animation->name);
    return ESP_OK;
}

esp_err_t system_ui_emoji_create_locked(lv_obj_t *parent, int32_t y, uint16_t scale)
{
    if (!parent) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_emoji_image) {
        return ESP_OK;
    }
    if (emoji_asset_root_exists(SYSTEM_UI_EMOJI_SYSTEM_FS_ROOT)) {
        s_emoji_root = SYSTEM_UI_EMOJI_SYSTEM_ROOT;
    } else if (emoji_asset_root_exists(SYSTEM_UI_EMOJI_FS_ROOT)) {
        s_emoji_root = SYSTEM_UI_EMOJI_ROOT;
    } else {
        ESP_LOGW(SYSTEM_UI_TAG,
                 "emoji assets missing at %s and %s; copy assets/emoji to /sdcard/emoji or rebuild SYSTEM",
                 SYSTEM_UI_EMOJI_FS_ROOT, SYSTEM_UI_EMOJI_SYSTEM_FS_ROOT);
        return ESP_ERR_NOT_FOUND;
    }
    ESP_LOGI(SYSTEM_UI_TAG, "emoji assets: %s", s_emoji_root);

    s_emoji_image = lv_image_create(parent);
    if (!s_emoji_image) {
        return ESP_ERR_NO_MEM;
    }

    lv_obj_add_flag(s_emoji_image, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_clear_flag(s_emoji_image, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(s_emoji_image, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_emoji_image, 0, 0);
    lv_obj_set_style_pad_all(s_emoji_image, 0, 0);
    lv_obj_align(s_emoji_image, LV_ALIGN_TOP_MID, 0, y);
    if (scale != 0) {
        lv_image_set_scale(s_emoji_image, scale);
    }

    system_ui_emoji_set_state_locked(0);
    return ESP_OK;
}

void system_ui_emoji_set_state_locked(int state)
{
    if (!s_emoji_image) {
        return;
    }
    if (s_emoji_state == state && s_emoji_timer) {
        return;
    }

    const char *name;
    switch (state) {
    case 1:
        name = "wakeup";      /* listening */
        break;
    case 2:
        name = "wait";        /* LLM thinking */
        break;
    case 3:
        name = "speaking";    /* TTS or text reply */
        break;
    case 4:
        name = "sad";         /* voice/LLM error */
        break;
    default:
        name = "idle";
        break;
    }

    esp_err_t err = emoji_play_locked(name, state);
    if (err != ESP_OK && strcmp(name, "idle") != 0) {
        emoji_play_locked("idle", 0);
    }
}

void system_ui_emoji_delete_locked(void)
{
    if (s_emoji_timer) {
        lv_timer_delete(s_emoji_timer);
        s_emoji_timer = NULL;
    }
    /* The image is a child of the chat tile and is deleted with its parent.
     * Do not delete it here: home_screen deletes the tile before this call. */
    s_emoji_image = NULL;
    s_emoji_animation = NULL;
    s_emoji_phase = NULL;
    s_emoji_frame = 0;
    s_emoji_state = -1;
    s_emoji_root = SYSTEM_UI_EMOJI_ROOT;
}
