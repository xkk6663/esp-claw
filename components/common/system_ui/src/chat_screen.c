/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_ui_private.h"

#include <stdio.h>
#include <string.h>

#include "esp_check.h"

/* GB2312 pinyin dictionary from pet_companion; the full CJK font on SD
 * covers all 6763 candidates. The baked-in subset is only a boot fallback. */
extern const lv_pinyin_dict_t g_pinyin_dict_simp[];

#define SYSTEM_UI_CHAT_MAX_BUBBLES 8U
#define SYSTEM_UI_CHAT_MARGIN_MIN 14
#define SYSTEM_UI_CHAT_MARGIN_MAX 28
#define SYSTEM_UI_CHAT_MSG_GAP 8
#define SYSTEM_UI_CHAT_BUBBLE_PCT 82
#define SYSTEM_UI_CHAT_ACCENT 0x22D3EE
#define SYSTEM_UI_CHAT_OK 0x34D399

typedef struct {
    lv_obj_t *row;
    int role;
} system_ui_chat_bubble_t;

static lv_obj_t *s_chat_stage;
static lv_obj_t *s_chat_status;
static lv_obj_t *s_chat_list;
static lv_obj_t *s_chat_hint;
static lv_obj_t *s_chat_input_root;
static lv_obj_t *s_chat_input_ta;
static lv_obj_t *s_chat_input_error;
static system_ui_chat_bubble_t s_chat_bubbles[SYSTEM_UI_CHAT_MAX_BUBBLES];
static size_t s_chat_bubble_count;
static system_ui_chat_send_cb_t s_chat_sender;
static void *s_chat_sender_ctx;
static lv_obj_t *s_chat_tts_btn;
static lv_obj_t *s_chat_tts_label;
static bool s_chat_tts_on = true;
static system_ui_chat_tts_get_cb_t s_chat_tts_get;
static system_ui_chat_tts_set_cb_t s_chat_tts_set;
static void *s_chat_tts_ctx;

static lv_timer_t *s_chat_anim_timer;
static uint32_t s_chat_anim_tick;
static lv_obj_t *s_chat_thinking_row;
static lv_obj_t *s_chat_thinking_label;
static lv_obj_t *s_chat_listening_row;
static lv_obj_t *s_chat_typing_row;
static lv_obj_t *s_chat_typing_label;
static char s_chat_typing_text[SYSTEM_UI_CHAT_TEXT_MAX + 1];
static char s_chat_typing_view[SYSTEM_UI_CHAT_TEXT_MAX + 1];
static size_t s_chat_typing_pos;
static bool s_chat_typing_active;
static lv_obj_t *s_chat_stream_row;
static lv_obj_t *s_chat_stream_label;
static int s_chat_stream_role = -1;
static int s_chat_voice_state;

static const char *system_ui_chat_state_text(int state)
{
    switch (state) {
    case 1:
        return "我在听… 松开 MODE";
    case 2:
        return "让我想想…";
    case 3:
        return "我在说…";
    case 4:
        return "刚刚没听清，再说一次？";
    default:
        return "我在。按住 MODE 跟我说";
    }
}

static uint32_t system_ui_chat_state_color(int state)
{
    switch (state) {
    case 1:
    case 2:
        return SYSTEM_UI_CHAT_ACCENT;
    case 3:
        return SYSTEM_UI_CHAT_OK;
    case 4:
        return 0xF87171;
    default:
        return SYSTEM_UI_COLOR_MUTED;
    }
}

static void system_ui_chat_scroll_to_bottom_locked(void)
{
    if (s_chat_list) {
        lv_obj_update_layout(s_chat_list);
        lv_obj_scroll_to_y(s_chat_list, LV_COORD_MAX, LV_ANIM_OFF);
    }
}

static lv_opa_t system_ui_chat_msg_opa(size_t age)
{
    static const uint8_t opacity[SYSTEM_UI_CHAT_MAX_BUBBLES] = {
        255, 225, 190, 160, 132, 108, 88, 72,
    };
    if (age >= SYSTEM_UI_CHAT_MAX_BUBBLES) {
        age = SYSTEM_UI_CHAT_MAX_BUBBLES - 1;
    }
    return (lv_opa_t)opacity[age];
}

static void system_ui_chat_fade_exec(void *obj, int32_t value)
{
    lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)value, 0);
}

static void system_ui_chat_fade_in(lv_obj_t *row, lv_opa_t target)
{
    lv_anim_t anim;

    lv_anim_init(&anim);
    lv_anim_set_var(&anim, row);
    lv_anim_set_values(&anim, 0, target);
    lv_anim_set_time(&anim, 220);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&anim, system_ui_chat_fade_exec);
    (void)lv_anim_start(&anim);
}

static void system_ui_chat_restyle_locked(void)
{
    for (size_t i = 0; i < s_chat_bubble_count; i++) {
        if (s_chat_bubbles[i].row) {
            size_t age = s_chat_bubble_count - 1 - i;
            lv_anim_delete(s_chat_bubbles[i].row, NULL);
            lv_obj_set_style_opa(s_chat_bubbles[i].row, system_ui_chat_msg_opa(age), 0);
        }
    }
}

static size_t system_ui_chat_utf8_next(const char *text, size_t pos)
{
    size_t len = strlen(text);

    if (pos < len) {
        pos++;
    }
    while (pos < len && ((unsigned char)text[pos] & 0xC0) == 0x80) {
        pos++;
    }
    return pos;
}

static void system_ui_chat_forget_row_locked(lv_obj_t *row)
{
    if (row == s_chat_typing_row) {
        s_chat_typing_active = false;
        s_chat_typing_row = NULL;
        s_chat_typing_label = NULL;
    }
    if (row == s_chat_thinking_row) {
        s_chat_thinking_row = NULL;
        s_chat_thinking_label = NULL;
    }
    if (row == s_chat_listening_row) {
        s_chat_listening_row = NULL;
    }
}

static void system_ui_chat_trim_locked(void)
{
    while (s_chat_bubble_count >= SYSTEM_UI_CHAT_MAX_BUBBLES) {
        lv_obj_t *old = s_chat_bubbles[0].row;
        system_ui_chat_forget_row_locked(old);
        if (old) {
            lv_anim_delete(old, NULL);
            lv_obj_delete(old);
        }
        for (size_t i = 1; i < s_chat_bubble_count; i++) {
            s_chat_bubbles[i - 1] = s_chat_bubbles[i];
        }
        s_chat_bubble_count--;
        memset(&s_chat_bubbles[s_chat_bubble_count], 0, sizeof(s_chat_bubbles[0]));
    }
}

static void system_ui_chat_remove_row_locked(lv_obj_t *row)
{
    if (!row) {
        return;
    }
    for (size_t i = 0; i < s_chat_bubble_count; i++) {
        if (s_chat_bubbles[i].row == row) {
            system_ui_chat_forget_row_locked(row);
            lv_anim_delete(row, NULL);
            lv_obj_delete(row);
            for (size_t j = i + 1; j < s_chat_bubble_count; j++) {
                s_chat_bubbles[j - 1] = s_chat_bubbles[j];
            }
            s_chat_bubble_count--;
            memset(&s_chat_bubbles[s_chat_bubble_count], 0, sizeof(s_chat_bubbles[0]));
            break;
        }
    }
    system_ui_chat_restyle_locked();
    system_ui_chat_scroll_to_bottom_locked();
}

static lv_obj_t *system_ui_chat_create_bubble_locked(int role, const char *text,
                                                     lv_obj_t **out_label)
{
    if (!s_chat_list) {
        return NULL;
    }

    system_ui_chat_trim_locked();

    lv_obj_t *row = lv_obj_create(s_chat_list);
    if (!row) {
        return NULL;
    }
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_height(row, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(row,
                          LV_FLEX_ALIGN_START,
                          role == 0 ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);

    lv_obj_t *bubble = lv_obj_create(row);
    if (!bubble) {
        lv_obj_delete(row);
        return NULL;
    }
    lv_obj_set_width(bubble, LV_PCT(SYSTEM_UI_CHAT_BUBBLE_PCT));
    lv_obj_set_height(bubble, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(bubble, 12, 0);
    lv_obj_set_style_bg_opa(bubble, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_left(bubble, role == 0 ? 4 : 12, 0);
    lv_obj_set_style_pad_right(bubble, 4, 0);
    lv_obj_set_style_pad_top(bubble, 3, 0);
    lv_obj_set_style_pad_bottom(bubble, 3, 0);
    lv_obj_clear_flag(bubble, LV_OBJ_FLAG_SCROLLABLE);
    if (role != 0) {
        lv_obj_set_style_border_width(bubble, 3, 0);
        lv_obj_set_style_border_side(bubble, LV_BORDER_SIDE_LEFT, 0);
        lv_obj_set_style_border_color(bubble, system_ui_color(SYSTEM_UI_CHAT_ACCENT), 0);
    } else {
        lv_obj_set_style_border_width(bubble, 0, 0);
    }

    lv_obj_t *label = lv_label_create(bubble);
    if (label) {
        lv_obj_set_width(label, LV_PCT(100));
        lv_obj_set_height(label, LV_SIZE_CONTENT);
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(label, role == 0 ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_style_text_color(label,
                                    system_ui_color(role == 0 ? SYSTEM_UI_CHAT_ACCENT
                                                              : SYSTEM_UI_COLOR_TEXT), 0);
        system_ui_apply_font(label);
        if (text && text[0]) {
            lv_label_set_text(label, text);
        }
    }

    s_chat_bubbles[s_chat_bubble_count].row = row;
    s_chat_bubbles[s_chat_bubble_count].role = role;
    s_chat_bubble_count++;
    system_ui_chat_restyle_locked();
    system_ui_chat_fade_in(row, system_ui_chat_msg_opa(0));
    system_ui_chat_scroll_to_bottom_locked();

    if (out_label) {
        *out_label = label;
    }
    return row;
}

static void system_ui_chat_add_bubble_locked(int role, const char *text)
{
    (void)system_ui_chat_create_bubble_locked(role, text, NULL);
}

static void system_ui_chat_typing_flush_locked(void)
{
    if (!s_chat_typing_active) {
        return;
    }
    s_chat_typing_active = false;
    if (s_chat_typing_label) {
        lv_label_set_text(s_chat_typing_label, s_chat_typing_text);
    }
    s_chat_typing_row = NULL;
    s_chat_typing_label = NULL;
}

static void system_ui_chat_typing_start_locked(const char *text)
{
    system_ui_chat_typing_flush_locked();
    if (!text || !text[0]) {
        return;
    }

    strlcpy(s_chat_typing_text, text, sizeof(s_chat_typing_text));
    s_chat_typing_pos = 0;
    lv_obj_t *label = NULL;
    s_chat_typing_row = system_ui_chat_create_bubble_locked(1, "", &label);
    if (!s_chat_typing_row || !label) {
        s_chat_typing_row = NULL;
        s_chat_typing_label = NULL;
        s_chat_typing_active = false;
        return;
    }
    s_chat_typing_label = label;
    s_chat_typing_active = true;
}

static void system_ui_chat_typing_tick_locked(void)
{
    if (!s_chat_typing_active || !s_chat_typing_label) {
        return;
    }

    size_t total = strlen(s_chat_typing_text);
    if (s_chat_typing_pos >= total) {
        s_chat_typing_active = false;
        s_chat_typing_row = NULL;
        s_chat_typing_label = NULL;
        return;
    }

    size_t remaining = total - s_chat_typing_pos;
    int step = remaining > 400 ? 8 : remaining > 250 ? 5 : remaining > 120 ? 3 : 1;
    while (step-- > 0 && s_chat_typing_pos < total) {
        s_chat_typing_pos = system_ui_chat_utf8_next(s_chat_typing_text, s_chat_typing_pos);
    }

    size_t visible = s_chat_typing_pos;
    if (visible >= sizeof(s_chat_typing_view)) {
        visible = sizeof(s_chat_typing_view) - 1;
    }
    memcpy(s_chat_typing_view, s_chat_typing_text, visible);
    s_chat_typing_view[visible] = '\0';
    lv_label_set_text(s_chat_typing_label, s_chat_typing_view);
    system_ui_chat_scroll_to_bottom_locked();

    if (s_chat_typing_pos >= total) {
        s_chat_typing_active = false;
        s_chat_typing_row = NULL;
        s_chat_typing_label = NULL;
        if (s_chat_voice_state == 0) {
            if (s_chat_status) {
                lv_label_set_text(s_chat_status, system_ui_chat_state_text(0));
                lv_obj_set_style_text_color(s_chat_status,
                                            system_ui_color(system_ui_chat_state_color(0)), 0);
            }
            system_ui_emoji_set_state_locked(0);
        }
    }
}

static void system_ui_chat_thinking_begin_locked(void)
{
    if (s_chat_thinking_row) {
        return;
    }
    lv_obj_t *label = NULL;
    s_chat_thinking_row = system_ui_chat_create_bubble_locked(1, "我在想", &label);
    s_chat_thinking_label = label;
}

static void system_ui_chat_thinking_end_locked(void)
{
    lv_obj_t *row = s_chat_thinking_row;
    if (!row) {
        return;
    }
    s_chat_thinking_row = NULL;
    s_chat_thinking_label = NULL;
    system_ui_chat_remove_row_locked(row);
}

static void system_ui_chat_thinking_tick_locked(void)
{
    if (!s_chat_thinking_row || !s_chat_thinking_label) {
        return;
    }
    static const char *dots[4] = { "我在想", "我在想.", "我在想..", "我在想..." };
    lv_label_set_text(s_chat_thinking_label, dots[(s_chat_anim_tick / 8) % 4]);
}

static void system_ui_chat_listening_begin_locked(void)
{
    if (s_chat_listening_row) {
        return;
    }
    lv_obj_t *label = NULL;
    s_chat_listening_row = system_ui_chat_create_bubble_locked(0, "聆听中…", &label);
    (void)label;
}

static void system_ui_chat_listening_end_locked(void)
{
    lv_obj_t *row = s_chat_listening_row;
    if (!row) {
        return;
    }
    s_chat_listening_row = NULL;
    system_ui_chat_remove_row_locked(row);
}

static void system_ui_chat_stream_clear_locked(void)
{
    if (s_chat_stream_row) {
        lv_obj_t *row = s_chat_stream_row;
        s_chat_stream_row = NULL;
        s_chat_stream_label = NULL;
        s_chat_stream_role = -1;
        system_ui_chat_remove_row_locked(row);
    } else {
        s_chat_stream_label = NULL;
        s_chat_stream_role = -1;
    }
}

/* One live ASR bubble: intermediate results replace its text instead of
 * appending a new user bubble every few hundred milliseconds. */
void system_ui_chat_update_stream_text_locked(int role, const char *text, bool final)
{
    if (!text || !text[0]) {
        system_ui_chat_stream_clear_locked();
        return;
    }

    if (!s_chat_list) {
        return;
    }

    if (!s_chat_stream_row || s_chat_stream_role != role) {
        system_ui_chat_stream_clear_locked();
        system_ui_chat_listening_end_locked();
        lv_obj_t *label = NULL;
        s_chat_stream_row = system_ui_chat_create_bubble_locked(role, text, &label);
        if (!s_chat_stream_row || !label) {
            s_chat_stream_row = NULL;
            s_chat_stream_label = NULL;
            s_chat_stream_role = -1;
            return;
        }
        s_chat_stream_label = label;
        s_chat_stream_role = role;
    } else if (s_chat_stream_label) {
        lv_label_set_text(s_chat_stream_label, text);
    }

    if (final) {
        /* The bubble is already part of the transcript; detach the draft
         * pointer so the next utterance creates a fresh row. */
        s_chat_stream_row = NULL;
        s_chat_stream_label = NULL;
        s_chat_stream_role = -1;
    }
    system_ui_chat_scroll_to_bottom_locked();
}

static void system_ui_chat_anim_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    if (!s_chat_list || !lv_obj_is_visible(s_chat_list)) {
        return;
    }
    s_chat_anim_tick++;
    system_ui_chat_thinking_tick_locked();
    system_ui_chat_typing_tick_locked();
}

static void system_ui_chat_input_close_locked(void);

static void system_ui_chat_tts_refresh_locked(void)
{
    if (!s_chat_tts_btn || !s_chat_tts_label) {
        return;
    }
    lv_label_set_text(s_chat_tts_label, s_chat_tts_on ? "语音 开" : "语音 关");
    if (s_chat_tts_on) {
        lv_obj_set_style_bg_color(s_chat_tts_btn, system_ui_color(SYSTEM_UI_CHAT_ACCENT), 0);
        lv_obj_set_style_bg_opa(s_chat_tts_btn, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_chat_tts_btn, 0, 0);
        lv_obj_set_style_text_color(s_chat_tts_label, system_ui_color(0x083344), 0);
    } else {
        lv_obj_set_style_bg_color(s_chat_tts_btn, system_ui_color(SYSTEM_UI_COLOR_SURFACE), 0);
        lv_obj_set_style_bg_opa(s_chat_tts_btn, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(s_chat_tts_btn, system_ui_color(SYSTEM_UI_COLOR_LINE), 0);
        lv_obj_set_style_border_width(s_chat_tts_btn, 1, 0);
        lv_obj_set_style_text_color(s_chat_tts_label, system_ui_color(SYSTEM_UI_COLOR_TEXT), 0);
    }
}

static void system_ui_chat_tts_button_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
        return;
    }
    bool next = !s_chat_tts_on;
    if (s_chat_tts_set && s_chat_tts_set(next, s_chat_tts_ctx) != ESP_OK) {
        return;
    }
    s_chat_tts_on = next;
    system_ui_chat_tts_refresh_locked();
}

static void system_ui_chat_clear_button_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
        system_ui_chat_input_close_locked();
        system_ui_chat_clear_locked();
    }
}

static void system_ui_chat_input_close_locked(void)
{
    if (s_chat_input_root) {
        lv_obj_add_flag(s_chat_input_root, LV_OBJ_FLAG_HIDDEN);
    }
}

void system_ui_chat_close_input_locked(void)
{
    system_ui_chat_input_close_locked();
}

static void system_ui_chat_input_set_error_locked(const char *text)
{
    if (s_chat_input_error) {
        lv_label_set_text(s_chat_input_error, text ? text : "");
        lv_obj_remove_flag(s_chat_input_error, LV_OBJ_FLAG_HIDDEN);
    }
}

static void system_ui_chat_input_send_locked(void)
{
    if (!s_chat_input_ta) {
        return;
    }
    const char *text = lv_textarea_get_text(s_chat_input_ta);
    if (!text || !text[0]) {
        system_ui_chat_input_set_error_locked("请输入文字");
        return;
    }
    if (!s_chat_sender) {
        system_ui_chat_input_set_error_locked("发送接口未就绪");
        return;
    }

    esp_err_t err = s_chat_sender(text, s_chat_sender_ctx);
    if (err == ESP_OK) {
        system_ui_chat_input_close_locked();
    } else if (err == ESP_ERR_INVALID_STATE) {
        system_ui_chat_input_set_error_locked("设备正在说话，请稍后");
    } else {
        system_ui_chat_input_set_error_locked("发送失败，请重试");
    }
}

static void system_ui_chat_input_send_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
        system_ui_chat_input_send_locked();
    }
}

static void system_ui_chat_input_cancel_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
        system_ui_chat_input_close_locked();
    }
}

static void system_ui_chat_input_kb_cb(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_READY) {
        system_ui_chat_input_send_locked();
    } else if (code == LV_EVENT_CANCEL) {
        system_ui_chat_input_close_locked();
    }
}

static void system_ui_chat_camera_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
        return;
    }
    if (!s_chat_sender) {
        system_ui_chat_add_bubble_locked(1, "看图接口未就绪");
        return;
    }

    esp_err_t err = s_chat_sender("请用摄像头拍一张照片，看看画面里有什么。", s_chat_sender_ctx);
    if (err == ESP_ERR_INVALID_STATE) {
        system_ui_chat_add_bubble_locked(1, "设备正在说话，请稍后再看图");
    } else if (err != ESP_OK) {
        system_ui_chat_add_bubble_locked(1, "看图指令发送失败，请重试");
    }
}

static void system_ui_chat_input_open_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
        return;
    }
    if (s_chat_input_root) {
        lv_obj_remove_flag(s_chat_input_root, LV_OBJ_FLAG_HIDDEN);
        if (s_chat_input_ta) {
            lv_textarea_set_text(s_chat_input_ta, "");
        }
        if (s_chat_input_error) {
            lv_obj_add_flag(s_chat_input_error, LV_OBJ_FLAG_HIDDEN);
        }
        if (s_chat_input_ta) {
            lv_obj_add_state(s_chat_input_ta, LV_STATE_FOCUSED);
        }
        return;
    }

    int32_t width = (int32_t)s_ui.width;
    int32_t height = (int32_t)s_ui.height;
    int32_t margin = system_ui_clamp_i32(system_ui_short_side_from(s_ui.width, s_ui.height) / 24,
                                         SYSTEM_UI_CHAT_MARGIN_MIN, SYSTEM_UI_CHAT_MARGIN_MAX);

    s_chat_input_root = lv_obj_create(s_ui.chat_tile);
    if (!s_chat_input_root) {
        return;
    }
    lv_obj_set_size(s_chat_input_root, width, height);
    lv_obj_set_style_radius(s_chat_input_root, 0, 0);
    lv_obj_set_style_bg_color(s_chat_input_root, system_ui_color(SYSTEM_UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_chat_input_root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_chat_input_root, 0, 0);
    lv_obj_set_style_pad_all(s_chat_input_root, 0, 0);
    lv_obj_clear_flag(s_chat_input_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_chat_input_root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_foreground(s_chat_input_root);

    lv_obj_t *title = lv_label_create(s_chat_input_root);
    if (title) {
        lv_label_set_text(title, "文字输入");
        lv_obj_set_style_text_color(title, system_ui_color(SYSTEM_UI_COLOR_TEXT), 0);
        system_ui_apply_font(title);
        lv_obj_align(title, LV_ALIGN_TOP_LEFT, margin, 14);
    }

    lv_obj_t *cancel = lv_obj_create(s_chat_input_root);
    if (cancel) {
        lv_obj_set_size(cancel, 64, 34);
        lv_obj_set_style_radius(cancel, 17, 0);
        lv_obj_set_style_bg_color(cancel, system_ui_color(SYSTEM_UI_COLOR_SURFACE), 0);
        lv_obj_set_style_bg_opa(cancel, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(cancel, system_ui_color(SYSTEM_UI_COLOR_LINE), 0);
        lv_obj_set_style_border_width(cancel, 1, 0);
        lv_obj_set_style_pad_all(cancel, 0, 0);
        lv_obj_clear_flag(cancel, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(cancel, LV_OBJ_FLAG_CLICKABLE);
        system_ui_add_click_feedback(cancel);
        lv_obj_add_event_cb(cancel, system_ui_chat_input_cancel_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_align(cancel, LV_ALIGN_TOP_RIGHT, -margin - 72, 14);

        lv_obj_t *cancel_label = lv_label_create(cancel);
        if (cancel_label) {
            lv_label_set_text(cancel_label, "取消");
            lv_obj_set_style_text_color(cancel_label, system_ui_color(SYSTEM_UI_COLOR_TEXT), 0);
            system_ui_apply_font(cancel_label);
            lv_obj_center(cancel_label);
        }
    }

    lv_obj_t *send = lv_obj_create(s_chat_input_root);
    if (send) {
        lv_obj_set_size(send, 64, 34);
        lv_obj_set_style_radius(send, 17, 0);
        lv_obj_set_style_bg_color(send, system_ui_color(SYSTEM_UI_CHAT_ACCENT), 0);
        lv_obj_set_style_bg_opa(send, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(send, 0, 0);
        lv_obj_set_style_pad_all(send, 0, 0);
        lv_obj_clear_flag(send, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(send, LV_OBJ_FLAG_CLICKABLE);
        system_ui_add_click_feedback(send);
        lv_obj_add_event_cb(send, system_ui_chat_input_send_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_align(send, LV_ALIGN_TOP_RIGHT, -margin, 14);

        lv_obj_t *send_label = lv_label_create(send);
        if (send_label) {
            lv_label_set_text(send_label, "发送");
            lv_obj_set_style_text_color(send_label, system_ui_color(0x083344), 0);
            system_ui_apply_font(send_label);
            lv_obj_center(send_label);
        }
    }

    s_chat_input_ta = lv_textarea_create(s_chat_input_root);
    if (!s_chat_input_ta) {
        system_ui_chat_input_close_locked();
        return;
    }
    lv_obj_set_size(s_chat_input_ta, width - margin * 2, 46);
    lv_obj_align(s_chat_input_ta, LV_ALIGN_TOP_LEFT, margin, 58);
    lv_textarea_set_one_line(s_chat_input_ta, true);
    lv_textarea_set_max_length(s_chat_input_ta, 120);
    lv_textarea_set_placeholder_text(s_chat_input_ta, "拼音或英文输入…");
    lv_obj_set_style_radius(s_chat_input_ta, 18, 0);
    lv_obj_set_style_bg_color(s_chat_input_ta, system_ui_color(SYSTEM_UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(s_chat_input_ta, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_chat_input_ta, system_ui_color(SYSTEM_UI_COLOR_LINE), 0);
    lv_obj_set_style_border_width(s_chat_input_ta, 1, 0);
    lv_obj_set_style_pad_left(s_chat_input_ta, 14, 0);
    lv_obj_set_style_pad_right(s_chat_input_ta, 14, 0);
    lv_obj_set_style_text_color(s_chat_input_ta, system_ui_color(SYSTEM_UI_COLOR_TEXT), 0);
    system_ui_apply_font(s_chat_input_ta);

    s_chat_input_error = lv_label_create(s_chat_input_root);
    if (s_chat_input_error) {
        lv_obj_set_width(s_chat_input_error, width - margin * 2);
        lv_label_set_text(s_chat_input_error, "");
        lv_obj_set_style_text_color(s_chat_input_error, system_ui_color(0xF87171), 0);
        system_ui_apply_font(s_chat_input_error);
        lv_obj_align(s_chat_input_error, LV_ALIGN_TOP_LEFT, margin, 110);
        lv_obj_add_flag(s_chat_input_error, LV_OBJ_FLAG_HIDDEN);
    }

    lv_obj_t *kb = lv_keyboard_create(s_chat_input_root);
    if (kb) {
        int32_t kb_h = system_ui_clamp_i32(height / 2, 160, 220);
        lv_obj_set_size(kb, width - margin * 2, kb_h);
        lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, -margin);
        lv_obj_set_style_radius(kb, 12, 0);
        lv_keyboard_set_textarea(kb, s_chat_input_ta);
        lv_keyboard_set_mode(kb, LV_KEYBOARD_MODE_TEXT_LOWER);
        lv_obj_clear_flag(kb, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(kb, system_ui_chat_input_kb_cb, LV_EVENT_READY, NULL);
        lv_obj_add_event_cb(kb, system_ui_chat_input_kb_cb, LV_EVENT_CANCEL, NULL);

        lv_obj_t *ime = lv_ime_pinyin_create(s_chat_input_root);
        if (ime) {
            lv_ime_pinyin_set_keyboard(ime, kb);
            lv_ime_pinyin_set_dict(ime, (lv_pinyin_dict_t *)g_pinyin_dict_simp);
            lv_ime_pinyin_set_mode(ime, LV_IME_PINYIN_MODE_K26);

            lv_obj_t *cand = lv_ime_pinyin_get_cand_panel(ime);
            if (cand) {
                lv_obj_set_size(cand, width - margin * 2, 48);
                lv_obj_align_to(cand, kb, LV_ALIGN_OUT_TOP_MID, 0, -6);
                lv_obj_set_style_bg_color(cand, system_ui_color(SYSTEM_UI_COLOR_SURFACE), 0);
                lv_obj_set_style_bg_opa(cand, LV_OPA_COVER, 0);
                lv_obj_set_style_border_color(cand, system_ui_color(SYSTEM_UI_COLOR_LINE), 0);
                lv_obj_set_style_border_width(cand, 1, 0);
                lv_obj_set_style_radius(cand, 10, 0);
                system_ui_apply_font(cand);
                if (s_ui.font) {
                    /* lv_ime_pinyin's candidate panel is a button matrix; its
                     * Chinese labels live in LV_PART_ITEMS, not LV_PART_MAIN. */
                    lv_obj_set_style_text_font(cand, s_ui.font, LV_PART_ITEMS);
                }
                lv_obj_set_style_text_color(cand, system_ui_color(SYSTEM_UI_COLOR_TEXT), LV_PART_ITEMS);
                lv_obj_set_style_bg_color(cand, system_ui_color(SYSTEM_UI_COLOR_SURFACE), LV_PART_ITEMS);
                lv_obj_set_style_bg_opa(cand, LV_OPA_COVER, LV_PART_ITEMS);
                lv_obj_clear_flag(cand, LV_OBJ_FLAG_SCROLLABLE);
            }
        }
    }

    lv_obj_t *hint = lv_label_create(s_chat_input_root);
    if (hint) {
        lv_obj_set_width(hint, width - margin * 2);
        lv_label_set_long_mode(hint, LV_LABEL_LONG_DOT);
        lv_label_set_text(hint, "点候选字上屏；英文直接输入。");
        lv_obj_set_style_text_color(hint, system_ui_color(SYSTEM_UI_COLOR_FAINT), 0);
        lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
        system_ui_apply_font(hint);
        lv_obj_align(hint, LV_ALIGN_TOP_LEFT, margin, 140);
    }

    lv_obj_add_state(s_chat_input_ta, LV_STATE_FOCUSED);
}

void system_ui_chat_add_text_locked(int role, const char *text)
{
    if (!text || !text[0]) {
        return;
    }
    if (role == 0) {
        system_ui_chat_stream_clear_locked();
        system_ui_chat_listening_end_locked();
        system_ui_chat_thinking_end_locked();
        system_ui_chat_typing_flush_locked();
        system_ui_chat_add_bubble_locked(0, text);
    } else {
        system_ui_chat_listening_end_locked();
        system_ui_chat_thinking_end_locked();
        system_ui_chat_typing_start_locked(text);
        if (s_chat_typing_active) {
            if (s_chat_status) {
                lv_label_set_text(s_chat_status, system_ui_chat_state_text(3));
                lv_obj_set_style_text_color(s_chat_status,
                                            system_ui_color(system_ui_chat_state_color(3)), 0);
            }
            system_ui_emoji_set_state_locked(3);
        }
    }
}

void system_ui_chat_set_state_locked(int state)
{
    s_chat_voice_state = state;
    int visual_state = state;
    if (s_chat_typing_active && (state == 0 || state == 2 || state == 3)) {
        visual_state = 3;
    }

    if (s_chat_status) {
        lv_label_set_text(s_chat_status, system_ui_chat_state_text(visual_state));
        lv_obj_set_style_text_color(s_chat_status,
                                    system_ui_color(system_ui_chat_state_color(visual_state)), 0);
    }
    if (s_chat_hint) {
        lv_obj_set_style_text_color(s_chat_hint,
                                    system_ui_color(state == 4 ? 0xF87171 : SYSTEM_UI_COLOR_FAINT), 0);
    }

    if (state == 1) {
        system_ui_chat_thinking_end_locked();
        system_ui_chat_listening_begin_locked();
    } else {
        system_ui_chat_listening_end_locked();
        if (state == 2 && !s_chat_typing_active) {
            system_ui_chat_thinking_begin_locked();
        } else {
            system_ui_chat_thinking_end_locked();
        }
    }
    system_ui_emoji_set_state_locked(visual_state);
}

void system_ui_chat_clear_locked(void)
{
    for (size_t i = 0; i < s_chat_bubble_count; i++) {
        if (s_chat_bubbles[i].row) {
            lv_anim_delete(s_chat_bubbles[i].row, NULL);
            lv_obj_delete(s_chat_bubbles[i].row);
            s_chat_bubbles[i].row = NULL;
        }
    }
    s_chat_bubble_count = 0;
    memset(s_chat_bubbles, 0, sizeof(s_chat_bubbles));
    s_chat_anim_tick = 0;
    s_chat_typing_active = false;
    s_chat_typing_row = NULL;
    s_chat_typing_label = NULL;
    s_chat_typing_pos = 0;
    s_chat_thinking_row = NULL;
    s_chat_thinking_label = NULL;
    s_chat_listening_row = NULL;
    s_chat_stream_row = NULL;
    s_chat_stream_label = NULL;
    s_chat_stream_role = -1;
    s_chat_voice_state = 0;
    if (s_chat_status) {
        lv_label_set_text(s_chat_status, system_ui_chat_state_text(0));
        lv_obj_set_style_text_color(s_chat_status,
                                    system_ui_color(system_ui_chat_state_color(0)), 0);
    }
    system_ui_emoji_set_state_locked(0);
    system_ui_chat_scroll_to_bottom_locked();
}

esp_err_t system_ui_chat_create_locked(lv_obj_t *tile)
{
    if (!tile) {
        return ESP_ERR_INVALID_ARG;
    }

    int32_t width = (int32_t)s_ui.width;
    int32_t height = (int32_t)s_ui.height;
    int32_t margin = system_ui_clamp_i32(system_ui_short_side_from(s_ui.width, s_ui.height) / 24,
                                         SYSTEM_UI_CHAT_MARGIN_MIN, SYSTEM_UI_CHAT_MARGIN_MAX);
    int32_t header_y = 14;

    lv_obj_t *title = lv_label_create(tile);
    ESP_RETURN_ON_FALSE(title != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create chat title failed");
    lv_label_set_text(title, "对话");
    lv_obj_set_style_text_color(title, system_ui_color(SYSTEM_UI_COLOR_TEXT), 0);
    system_ui_apply_font(title);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, margin, header_y);

    int32_t stage_w = system_ui_clamp_i32(width * 29 / 100, 180, 250);
    int32_t stage_x = margin;
    int32_t stage_y = header_y + 44;
    int32_t stage_h = height - stage_y - 46;
    if (stage_h < 120) {
        stage_h = 120;
    }

    s_chat_stage = lv_obj_create(tile);
    ESP_RETURN_ON_FALSE(s_chat_stage != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create chat stage failed");
    lv_obj_set_size(s_chat_stage, stage_w, stage_h);
    lv_obj_align(s_chat_stage, LV_ALIGN_TOP_LEFT, stage_x, stage_y);
    lv_obj_set_style_bg_opa(s_chat_stage, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_chat_stage, 0, 0);
    lv_obj_set_style_pad_all(s_chat_stage, 0, 0);
    lv_obj_clear_flag(s_chat_stage, LV_OBJ_FLAG_SCROLLABLE);

    s_chat_status = lv_label_create(s_chat_stage);
    ESP_RETURN_ON_FALSE(s_chat_status != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create chat status failed");
    lv_obj_set_width(s_chat_status, stage_w);
    lv_obj_set_height(s_chat_status, LV_SIZE_CONTENT);
    lv_label_set_long_mode(s_chat_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(s_chat_status, system_ui_color(SYSTEM_UI_COLOR_MUTED), 0);
    lv_obj_set_style_text_align(s_chat_status, LV_TEXT_ALIGN_CENTER, 0);
    system_ui_apply_font(s_chat_status);
    uint16_t emoji_scale = (uint16_t)system_ui_clamp_i32((stage_w - 12) * 256 / 200, 180, 288);
    int32_t avatar_h = (int32_t)(104 * emoji_scale / 256);
    int32_t status_y = 8 + avatar_h + 12;
    lv_obj_align(s_chat_status, LV_ALIGN_TOP_MID, 0, status_y);

    lv_obj_t *input = lv_obj_create(tile);
    ESP_RETURN_ON_FALSE(input != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create chat input failed");
    lv_obj_set_size(input, 64, 34);
    lv_obj_set_style_radius(input, 17, 0);
    lv_obj_set_style_bg_color(input, system_ui_color(SYSTEM_UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(input, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(input, system_ui_color(SYSTEM_UI_COLOR_LINE), 0);
    lv_obj_set_style_border_width(input, 1, 0);
    lv_obj_set_style_pad_all(input, 0, 0);
    lv_obj_clear_flag(input, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(input, LV_OBJ_FLAG_CLICKABLE);
    system_ui_add_click_feedback(input);
    lv_obj_add_event_cb(input, system_ui_chat_input_open_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_align(input, LV_ALIGN_TOP_RIGHT, -margin - 72, header_y);

    lv_obj_t *input_label = lv_label_create(input);
    if (input_label) {
        lv_label_set_text(input_label, "输入");
        lv_obj_set_style_text_color(input_label, system_ui_color(SYSTEM_UI_COLOR_TEXT), 0);
        system_ui_apply_font(input_label);
        lv_obj_center(input_label);
    }

    lv_obj_t *clear = lv_obj_create(tile);
    ESP_RETURN_ON_FALSE(clear != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create chat clear failed");
    lv_obj_set_size(clear, 72, 34);
    lv_obj_set_style_radius(clear, 17, 0);
    lv_obj_set_style_bg_color(clear, system_ui_color(SYSTEM_UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(clear, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(clear, system_ui_color(SYSTEM_UI_COLOR_LINE), 0);
    lv_obj_set_style_border_width(clear, 1, 0);
    lv_obj_set_style_pad_all(clear, 0, 0);
    lv_obj_clear_flag(clear, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(clear, LV_OBJ_FLAG_CLICKABLE);
    system_ui_add_click_feedback(clear);
    lv_obj_add_event_cb(clear, system_ui_chat_clear_button_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_align(clear, LV_ALIGN_TOP_RIGHT, -margin, header_y);

    lv_obj_t *clear_label = lv_label_create(clear);
    if (clear_label) {
        lv_label_set_text(clear_label, "清空");
        lv_obj_set_style_text_color(clear_label, system_ui_color(SYSTEM_UI_COLOR_TEXT), 0);
        system_ui_apply_font(clear_label);
        lv_obj_center(clear_label);
    }

    lv_obj_t *camera = lv_obj_create(tile);
    ESP_RETURN_ON_FALSE(camera != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create chat camera failed");
    lv_obj_set_size(camera, 64, 34);
    lv_obj_set_style_radius(camera, 17, 0);
    lv_obj_set_style_bg_color(camera, system_ui_color(SYSTEM_UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(camera, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(camera, system_ui_color(SYSTEM_UI_COLOR_LINE), 0);
    lv_obj_set_style_border_width(camera, 1, 0);
    lv_obj_set_style_pad_all(camera, 0, 0);
    lv_obj_clear_flag(camera, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(camera, LV_OBJ_FLAG_CLICKABLE);
    system_ui_add_click_feedback(camera);
    lv_obj_add_event_cb(camera, system_ui_chat_camera_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_align(camera, LV_ALIGN_TOP_RIGHT, -margin - 144, header_y);

    lv_obj_t *camera_label = lv_label_create(camera);
    if (camera_label) {
        lv_label_set_text(camera_label, "看图");
        lv_obj_set_style_text_color(camera_label, system_ui_color(SYSTEM_UI_COLOR_TEXT), 0);
        system_ui_apply_font(camera_label);
        lv_obj_center(camera_label);
    }

    s_chat_tts_on = s_chat_tts_get ? s_chat_tts_get(s_chat_tts_ctx) : true;
    s_chat_tts_btn = lv_obj_create(s_chat_stage);
    ESP_RETURN_ON_FALSE(s_chat_tts_btn != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create tts toggle failed");
    lv_obj_set_size(s_chat_tts_btn, 78, 34);
    lv_obj_set_style_radius(s_chat_tts_btn, 17, 0);
    lv_obj_set_style_pad_all(s_chat_tts_btn, 0, 0);
    lv_obj_clear_flag(s_chat_tts_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_chat_tts_btn, LV_OBJ_FLAG_CLICKABLE);
    system_ui_add_click_feedback(s_chat_tts_btn);
    lv_obj_add_event_cb(s_chat_tts_btn, system_ui_chat_tts_button_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_align(s_chat_tts_btn, LV_ALIGN_BOTTOM_MID, 0, -8);
    s_chat_tts_label = lv_label_create(s_chat_tts_btn);
    ESP_RETURN_ON_FALSE(s_chat_tts_label != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create tts label failed");
    system_ui_apply_font(s_chat_tts_label);
    lv_obj_center(s_chat_tts_label);
    system_ui_chat_tts_refresh_locked();

    /* Left-side character stage, pet_companion style. The emoji keeps its
     * native 200x104 aspect and is scaled to fit the stage width. If the SD
     * assets are missing, create returns NOT_FOUND and the page stays usable. */
    (void)system_ui_emoji_create_locked(s_chat_stage, 8, emoji_scale);

    int32_t chat_x = stage_x + stage_w + 10;
    int32_t chat_w = width - chat_x - margin;
    int32_t chat_h = stage_h;
    if (chat_w < 120) {
        chat_x = stage_x + stage_w + 6;
        chat_w = width - chat_x - margin;
    }

    s_chat_list = lv_obj_create(tile);
    ESP_RETURN_ON_FALSE(s_chat_list != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create chat list failed");
    lv_obj_set_size(s_chat_list, chat_w, chat_h);
    lv_obj_align(s_chat_list, LV_ALIGN_TOP_LEFT, chat_x, stage_y);
    lv_obj_set_style_bg_opa(s_chat_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_chat_list, 0, 0);
    lv_obj_set_style_pad_all(s_chat_list, 0, 0);
    lv_obj_set_style_pad_row(s_chat_list, SYSTEM_UI_CHAT_MSG_GAP, 0);
    lv_obj_set_flex_flow(s_chat_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_chat_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    lv_obj_set_scroll_dir(s_chat_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_chat_list, LV_SCROLLBAR_MODE_AUTO);

    s_chat_anim_timer = lv_timer_create(system_ui_chat_anim_timer_cb, 50, NULL);
    s_chat_anim_tick = 0;

    s_chat_hint = lv_label_create(tile);
    ESP_RETURN_ON_FALSE(s_chat_hint != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create chat hint failed");
    lv_obj_set_width(s_chat_hint, width - margin * 2);
    lv_label_set_long_mode(s_chat_hint, LV_LABEL_LONG_DOT);
    lv_label_set_text(s_chat_hint, "MODE 按住说话；SET 收起；输入支持拼音");
    lv_obj_set_style_text_color(s_chat_hint, system_ui_color(SYSTEM_UI_COLOR_FAINT), 0);
    lv_obj_set_style_text_align(s_chat_hint, LV_TEXT_ALIGN_CENTER, 0);
    system_ui_apply_font(s_chat_hint);
    lv_obj_align(s_chat_hint, LV_ALIGN_BOTTOM_MID, 0, -10);

    system_ui_chat_set_state_locked(0);
    system_ui_chat_add_bubble_locked(1, "我在。按住 MODE 跟我说，或者点“输入”打字。");
    return ESP_OK;
}

void system_ui_chat_delete_locked(void)
{
    if (s_chat_anim_timer) {
        lv_timer_delete(s_chat_anim_timer);
        s_chat_anim_timer = NULL;
    }
    s_chat_anim_tick = 0;
    system_ui_emoji_delete_locked();
    s_chat_stage = NULL;
    s_chat_status = NULL;
    s_chat_list = NULL;
    s_chat_hint = NULL;
    s_chat_tts_btn = NULL;
    s_chat_tts_label = NULL;
    s_chat_input_root = NULL;
    s_chat_input_ta = NULL;
    s_chat_input_error = NULL;
    s_chat_bubble_count = 0;
    memset(s_chat_bubbles, 0, sizeof(s_chat_bubbles));
    s_chat_typing_active = false;
    s_chat_typing_row = NULL;
    s_chat_typing_label = NULL;
    s_chat_typing_pos = 0;
    s_chat_thinking_row = NULL;
    s_chat_thinking_label = NULL;
    s_chat_listening_row = NULL;
    s_chat_stream_row = NULL;
    s_chat_stream_label = NULL;
    s_chat_stream_role = -1;
    s_chat_voice_state = 0;
}

esp_err_t system_ui_chat_add_text(int role, const char *text)
{
    ESP_RETURN_ON_FALSE(text != NULL && text[0], ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "chat text missing");
    ESP_RETURN_ON_FALSE(s_ui.started, ESP_ERR_INVALID_STATE, SYSTEM_UI_TAG, "runtime not started");

    system_ui_work_event_t event = {
        .type = SYSTEM_UI_WORK_EVENT_CHAT_TEXT,
        .generation = s_ui.generation,
    };
    event.chat_text.role = role ? 1 : 0;
    strlcpy(event.chat_text.text, text, sizeof(event.chat_text.text));
    return system_ui_post_work_event(&event, pdMS_TO_TICKS(100));
}

esp_err_t system_ui_chat_update_stream_text(int role, const char *text, bool final)
{
    ESP_RETURN_ON_FALSE(s_ui.started, ESP_ERR_INVALID_STATE, SYSTEM_UI_TAG, "runtime not started");

    system_ui_work_event_t event = {
        .type = SYSTEM_UI_WORK_EVENT_CHAT_STREAM_TEXT,
        .generation = s_ui.generation,
    };
    event.chat_stream.role = role ? 1 : 0;
    event.chat_stream.final = final;
    strlcpy(event.chat_stream.text, text ? text : "", sizeof(event.chat_stream.text));
    return system_ui_post_work_event(&event, pdMS_TO_TICKS(100));
}

esp_err_t system_ui_chat_set_state(int state)
{
    ESP_RETURN_ON_FALSE(s_ui.started, ESP_ERR_INVALID_STATE, SYSTEM_UI_TAG, "runtime not started");

    system_ui_work_event_t event = {
        .type = SYSTEM_UI_WORK_EVENT_CHAT_STATE,
        .generation = s_ui.generation,
    };
    event.chat_state.state = state;
    return system_ui_post_work_event(&event, pdMS_TO_TICKS(100));
}

esp_err_t system_ui_set_chat_sender(system_ui_chat_send_cb_t cb, void *user_ctx)
{
    s_chat_sender = cb;
    s_chat_sender_ctx = user_ctx;
    return ESP_OK;
}

esp_err_t system_ui_set_chat_tts_callbacks(system_ui_chat_tts_get_cb_t get,
                                           system_ui_chat_tts_set_cb_t set,
                                           void *user_ctx)
{
    s_chat_tts_get = get;
    s_chat_tts_set = set;
    s_chat_tts_ctx = user_ctx;
    return ESP_OK;
}

esp_err_t system_ui_chat_clear(void)
{
    ESP_RETURN_ON_FALSE(s_ui.started, ESP_ERR_INVALID_STATE, SYSTEM_UI_TAG, "runtime not started");
    ESP_RETURN_ON_ERROR(system_ui_lock(), SYSTEM_UI_TAG, "lock failed");
    system_ui_chat_input_close_locked();
    system_ui_chat_clear_locked();
    system_ui_unlock();
    return ESP_OK;
}
