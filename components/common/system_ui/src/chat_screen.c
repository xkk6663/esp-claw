/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_ui_private.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "zlib.h"

#include "esp_check.h"
#include "esp_heap_caps.h"

/* GB2312 pinyin dictionary from pet_companion; the full CJK font on SD
 * covers all 6763 candidates. The baked-in subset is only a boot fallback. */
extern const lv_pinyin_dict_t g_pinyin_dict_simp[];

#define SYSTEM_UI_CHAT_MAX_BUBBLES 8U
#define SYSTEM_UI_CHAT_MARGIN_MIN 14
#define SYSTEM_UI_CHAT_MARGIN_MAX 28
#define SYSTEM_UI_CHAT_MSG_GAP 8
#define SYSTEM_UI_CHAT_BUBBLE_PCT 100
#define SYSTEM_UI_CHAT_EDGE_GAP 8
#define SYSTEM_UI_CHAT_ACCENT 0x22D3EE
#define SYSTEM_UI_CHAT_OK 0x34D399
#define SYSTEM_UI_CAMERA_JPEG_PATH "/sdcard/camera.jpg"
#define SYSTEM_UI_CAMERA_PATH "/sdcard/camera_preview.raw"
#define SYSTEM_UI_GENERATED_IMAGE_SIGNAL "/sdcard/chat_generated_image.txt"
#define SYSTEM_UI_GENERATED_PREVIEW_PATH "/sdcard/chat_generated_preview.raw"
#define SYSTEM_UI_CAMERA_RAW_WIDTH 320
#define SYSTEM_UI_CAMERA_RAW_HEIGHT 240
#define SYSTEM_UI_CAMERA_RAW_BYTES ((size_t)SYSTEM_UI_CAMERA_RAW_WIDTH * SYSTEM_UI_CAMERA_RAW_HEIGHT * 2U)
#define SYSTEM_UI_PHOTO_THUMB_W 224
#define SYSTEM_UI_PHOTO_THUMB_H 168
#define SYSTEM_UI_PHOTO_CARD_BOTTOM_GAP 110
#define SYSTEM_UI_PHOTO_CARD_VISIBLE_MS 10000U
#define SYSTEM_UI_PHOTO_POLL_TICKS 20U
#define SYSTEM_UI_PHOTO_STABLE_POLLS 1U

typedef struct {
    lv_obj_t *row;
    int role;
} system_ui_chat_bubble_t;

static lv_obj_t *s_chat_stage;
static lv_obj_t *s_chat_status;
static lv_obj_t *s_chat_list;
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
static lv_obj_t *s_chat_photo_card;
static int32_t s_chat_photo_card_w = SYSTEM_UI_PHOTO_THUMB_W;
static int32_t s_chat_photo_center_off;
static lv_obj_t *s_chat_photo_img;
static lv_obj_t *s_chat_photo_viewer;
static lv_obj_t *s_chat_photo_viewer_img;
static uint8_t *s_chat_photo_pixels;
static lv_image_dsc_t s_chat_photo_dsc;
static bool s_chat_photo_file_mode;
static char s_chat_photo_file_src[256];
static bool s_chat_photo_have_baseline;
static time_t s_chat_photo_last_mtime;
static long s_chat_photo_last_size;
static time_t s_chat_photo_pending_mtime;
static long s_chat_photo_pending_size;
static uint32_t s_chat_photo_pending_count;
static uint32_t s_chat_photo_poll_tick;
static uint32_t s_chat_photo_shown_at;
static lv_point_t s_chat_photo_press_point;
static bool s_chat_photo_press_valid;
static bool s_chat_photo_swiped;
static long s_chat_gen_last_size;
static time_t s_chat_gen_last_mtime;
static bool s_chat_gen_have_baseline;
static void system_ui_chat_photo_tick_locked(void);

static const char *system_ui_chat_state_text(int state)
{
    switch (state) {
    case 1:
        return "聆听";
    case 2:
        return "思考";
    case 3:
        return "说话";
    case 4:
        return "没听清";
    default:
        return "待机";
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

static bool system_ui_chat_photo_stat(long *size, time_t *mtime)
{
    struct stat st;
    if (stat(SYSTEM_UI_CAMERA_PATH, &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    *size = (long)st.st_size;
    *mtime = st.st_mtime;
    return true;
}

static bool system_ui_chat_photo_is_complete_raw(long size)
{
    /* The Lua capture publishes a fixed-size RGB565 buffer via rename. A
     * complete file therefore has exactly this size; a truncated temp file
     * never appears under the final name. */
    return size == (long)SYSTEM_UI_CAMERA_RAW_BYTES;
}

static bool system_ui_chat_photo_load_raw_path_wh(const char *path, uint32_t width, uint32_t height)
{
    FILE *file = fopen(path, "rb");
    uint8_t *pixels;
    uint8_t *old_pixels;
    size_t read_bytes;
    size_t bytes = (size_t)width * height * 2U;

    if (!file || width == 0 || height == 0) {
        if (file) {
            fclose(file);
        }
        return false;
    }
    pixels = heap_caps_malloc(bytes, MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM);
    if (!pixels) {
        fclose(file);
        return false;
    }
    read_bytes = fread(pixels, 1, bytes, file);
    fclose(file);
    if (read_bytes != bytes) {
        heap_caps_free(pixels);
        return false;
    }

    /* Switch the image to the new buffer first; only then release the old
     * buffer. Setting the source to NULL and freeing immediately can leave
     * the renderer holding a pointer to the old pixels during the next
     * refresh, which crashes on the second camera capture. */
    old_pixels = s_chat_photo_pixels;
    s_chat_photo_pixels = pixels;

    memset(&s_chat_photo_dsc, 0, sizeof(s_chat_photo_dsc));
    s_chat_photo_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_chat_photo_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s_chat_photo_dsc.header.w = width;
    s_chat_photo_dsc.header.h = height;
    s_chat_photo_dsc.header.stride = width * 2U;
    s_chat_photo_dsc.data_size = bytes;
    s_chat_photo_dsc.data = s_chat_photo_pixels;
    if (s_chat_photo_img) {
        lv_image_set_src(s_chat_photo_img, &s_chat_photo_dsc);
    }
    if (s_chat_photo_viewer_img && s_chat_photo_viewer &&
        !lv_obj_has_flag(s_chat_photo_viewer, LV_OBJ_FLAG_HIDDEN)) {
        lv_image_set_src(s_chat_photo_viewer_img, &s_chat_photo_dsc);
    }
    if (old_pixels) {
        heap_caps_free(old_pixels);
    }
    s_chat_photo_file_mode = false;
    return true;
}

static bool system_ui_chat_photo_load_raw_path(const char *path)
{
    return system_ui_chat_photo_load_raw_path_wh(path, SYSTEM_UI_CAMERA_RAW_WIDTH,
                                                SYSTEM_UI_CAMERA_RAW_HEIGHT);
}

static bool system_ui_chat_generated_stat(long *size, time_t *mtime)
{
    struct stat st;
    if (stat(SYSTEM_UI_GENERATED_IMAGE_SIGNAL, &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    *size = (long)st.st_size;
    *mtime = st.st_mtime;
    return true;
}

static bool system_ui_chat_generated_read_path(char *out, size_t out_size)
{
    FILE *file = fopen(SYSTEM_UI_GENERATED_IMAGE_SIGNAL, "r");
    size_t len;

    if (!file) {
        return false;
    }
    if (!fgets(out, (int)out_size, file)) {
        fclose(file);
        return false;
    }
    fclose(file);
    len = strlen(out);
    while (len > 0 && (out[len - 1] == '\n' || out[len - 1] == '\r')) {
        out[--len] = '\0';
    }
    return len > 1 && out[0] == '/';
}

typedef struct {
    z_stream zs;
    FILE *file;
    uint32_t width;
    uint32_t height;
    uint8_t bpp;
    uint8_t color_type;
    size_t rowbytes;
    uint8_t *cur;
    uint8_t *prev;
    uint16_t *preview;
    uint32_t preview_w;
    uint32_t preview_h;
    uint8_t palette[768];
    uint16_t palette_colors;
    uint32_t src_y;
    uint32_t dst_y;
    bool failed;
} system_ui_png_stream_t;

static uint32_t system_ui_png_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static uint8_t system_ui_png_paeth(uint8_t a, uint8_t b, uint8_t c)
{
    int p = (int)a + (int)b - (int)c;
    int pa = p > a ? p - a : a - p;
    int pb = p > b ? p - b : b - p;
    int pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) {
        return a;
    }
    return pb <= pc ? b : c;
}

static void system_ui_png_row(system_ui_png_stream_t *ctx)
{
    uint8_t *p = ctx->cur + 1;
    uint8_t filter = ctx->cur[0];

    for (size_t i = 0; i < ctx->rowbytes; i++) {
        uint8_t left = i >= ctx->bpp ? p[i - ctx->bpp] : 0;
        uint8_t up = ctx->prev[i];
        uint8_t upleft = i >= ctx->bpp ? ctx->prev[i - ctx->bpp] : 0;
        if (filter == 1) {
            p[i] = (uint8_t)(p[i] + left);
        } else if (filter == 2) {
            p[i] = (uint8_t)(p[i] + up);
        } else if (filter == 3) {
            p[i] = (uint8_t)(p[i] + ((uint16_t)left + up) / 2U);
        } else if (filter == 4) {
            p[i] = (uint8_t)(p[i] + system_ui_png_paeth(left, up, upleft));
        } else if (filter != 0) {
            ctx->failed = true;
            return;
        }
    }

    while (ctx->dst_y < ctx->preview_h &&
           (uint32_t)((uint64_t)ctx->dst_y * ctx->height / ctx->preview_h) == ctx->src_y) {
        for (uint32_t x = 0; x < ctx->preview_w; x++) {
            uint32_t sx = (uint32_t)((uint64_t)x * ctx->width / ctx->preview_w);
            const uint8_t *px = p + (size_t)sx * ctx->bpp;
            uint8_t r, g, b;
            if (ctx->color_type == 3) {
                uint8_t idx = px[0];
                if (idx >= ctx->palette_colors) {
                    r = g = b = 0;
                } else {
                    r = ctx->palette[idx * 3];
                    g = ctx->palette[idx * 3 + 1];
                    b = ctx->palette[idx * 3 + 2];
                }
            } else if (ctx->bpp >= 3) {
                r = px[0];
                g = px[1];
                b = px[2];
            } else {
                r = g = b = px[0];
            }
            ctx->preview[ctx->dst_y * ctx->preview_w + x] =
                (uint16_t)(((uint16_t)(r >> 3) << 11) |
                           ((uint16_t)(g >> 2) << 5) |
                           (uint16_t)(b >> 3));
        }
        ctx->dst_y++;
    }
    ctx->src_y++;
    memcpy(ctx->prev, p, ctx->rowbytes);
}

static bool system_ui_chat_generated_make_preview(const char *path,
                                                  uint32_t *out_w,
                                                  uint32_t *out_h)
{
    FILE *file = NULL;
    system_ui_png_stream_t ctx = {0};
    uint8_t header[8];
    uint8_t chunk[8];
    uint8_t data[512];
    char tmp_path[132];
    bool ok = false;
    size_t total = 0;

    if (out_w) {
        *out_w = 0;
    }
    if (out_h) {
        *out_h = 0;
    }
    if (!path || path[0] != '/') {
        return false;
    }
    file = fopen(path, "rb");
    if (!file) {
        ESP_LOGE(SYSTEM_UI_TAG, "generated preview open failed path=%s", path);
        return false;
    }
    if (fread(header, 1, sizeof(header), file) != sizeof(header) ||
        memcmp(header, "\x89PNG\r\n\x1a\n", 8) != 0) {
        ESP_LOGE(SYSTEM_UI_TAG, "generated preview not png path=%s", path);
        goto cleanup;
    }

    while (fread(chunk, 1, sizeof(chunk), file) == sizeof(chunk)) {
        uint32_t len = system_ui_png_be32(chunk);
        const uint8_t *type = chunk + 4;
        if (len > 0x01000000U) {
            break;
        }
        if (memcmp(type, "IHDR", 4) == 0) {
            uint8_t ihdr[13];
            if (len != sizeof(ihdr) || fread(ihdr, 1, sizeof(ihdr), file) != sizeof(ihdr)) {
                break;
            }
            ctx.width = system_ui_png_be32(ihdr);
            ctx.height = system_ui_png_be32(ihdr + 4);
            uint8_t depth = ihdr[8];
            ctx.color_type = ihdr[9];
            if (ihdr[10] != 0 || ihdr[11] != 0 || ihdr[12] != 0 || depth != 8) {
                ESP_LOGE(SYSTEM_UI_TAG, "generated preview unsupported depth=%u interlace=%u",
                         depth, ihdr[12]);
                goto cleanup;
            }
            if (ctx.color_type == 6) {
                ctx.bpp = 4;
            } else if (ctx.color_type == 2) {
                ctx.bpp = 3;
            } else if (ctx.color_type == 0) {
                ctx.bpp = 1;
            } else if (ctx.color_type == 4) {
                ctx.bpp = 2;
            } else if (ctx.color_type == 3) {
                ctx.bpp = 1;
            } else {
                ESP_LOGE(SYSTEM_UI_TAG, "generated preview unsupported color=%u", ctx.color_type);
                goto cleanup;
            }
            if (ctx.width == 0 || ctx.height == 0 || ctx.width > 2048 || ctx.height > 2048) {
                goto cleanup;
            }
            if (ctx.width >= ctx.height) {
                ctx.preview_w = SYSTEM_UI_CAMERA_RAW_WIDTH;
                ctx.preview_h = (uint32_t)(((uint64_t)ctx.height * SYSTEM_UI_CAMERA_RAW_WIDTH +
                                            ctx.width / 2U) / ctx.width);
            } else {
                ctx.preview_h = SYSTEM_UI_CAMERA_RAW_HEIGHT;
                ctx.preview_w = (uint32_t)(((uint64_t)ctx.width * SYSTEM_UI_CAMERA_RAW_HEIGHT +
                                            ctx.height / 2U) / ctx.height);
            }
            if (ctx.preview_w == 0 || ctx.preview_h == 0) {
                goto cleanup;
            }
            ctx.rowbytes = (size_t)ctx.width * ctx.bpp;
            ctx.cur = heap_caps_malloc(ctx.rowbytes + 1, MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM);
            ctx.prev = heap_caps_calloc(1, ctx.rowbytes, MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM);
            ctx.preview = heap_caps_malloc((size_t)ctx.preview_w * ctx.preview_h * 2U,
                                           MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM);
            if (!ctx.cur || !ctx.prev || !ctx.preview) {
                ESP_LOGE(SYSTEM_UI_TAG, "generated preview alloc failed w=%lu h=%lu",
                         (unsigned long)ctx.width, (unsigned long)ctx.height);
                goto cleanup;
            }
            memset(&ctx.zs, 0, sizeof(ctx.zs));
            if (inflateInit(&ctx.zs) != Z_OK) {
                goto cleanup;
            }
            ctx.zs.next_out = ctx.cur;
            ctx.zs.avail_out = ctx.rowbytes + 1;
        } else if (memcmp(type, "PLTE", 4) == 0 && len <= sizeof(ctx.palette)) {
            if (fread(ctx.palette, 1, len, file) != len) {
                break;
            }
            ctx.palette_colors = (uint16_t)(len / 3U);
        } else if (memcmp(type, "IDAT", 4) == 0) {
            uint32_t remain = len;
            while (remain > 0) {
                uint32_t n = remain > sizeof(data) ? sizeof(data) : remain;
                if (fread(data, 1, n, file) != n) {
                    ctx.failed = true;
                    break;
                }
                ctx.zs.next_in = data;
                ctx.zs.avail_in = n;
                while (ctx.zs.avail_in > 0 && !ctx.failed) {
                    int ret = inflate(&ctx.zs, Z_NO_FLUSH);
                    if (ctx.zs.avail_out == 0) {
                        system_ui_png_row(&ctx);
                        ctx.zs.next_out = ctx.cur;
                        ctx.zs.avail_out = ctx.rowbytes + 1;
                    }
                    if (ret == Z_STREAM_END) {
                        break;
                    }
                    if (ret != Z_OK && ret != Z_BUF_ERROR) {
                        ESP_LOGE(SYSTEM_UI_TAG, "generated preview inflate err=%d", ret);
                        ctx.failed = true;
                        break;
                    }
                }
                remain -= n;
            }
        } else {
            if (len > 0 && fseek(file, (long)len, SEEK_CUR) != 0) {
                break;
            }
        }
        if (ctx.failed) {
            break;
        }
        if (len > 0 && memcmp(type, "PLTE", 4) != 0) {
            if (fseek(file, 4, SEEK_CUR) != 0) { /* CRC */
                break;
            }
        } else {
            fseek(file, 4, SEEK_CUR);
        }
        total += len;
        if (memcmp(type, "IEND", 4) == 0) {
            break;
        }
    }

    if (!ctx.failed && ctx.zs.state && ctx.dst_y == ctx.preview_h) {
        ok = true;
        if (out_w) {
            *out_w = ctx.preview_w;
        }
        if (out_h) {
            *out_h = ctx.preview_h;
        }
    }
    if (!ok) {
        ESP_LOGE(SYSTEM_UI_TAG, "generated preview decode incomplete rows=%lu bytes=%lu",
                 (unsigned long)ctx.dst_y, (unsigned long)total);
        goto cleanup;
    }

    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", SYSTEM_UI_GENERATED_PREVIEW_PATH);
    FILE *out = fopen(tmp_path, "wb");
    if (out) {
        size_t preview_bytes = (size_t)ctx.preview_w * ctx.preview_h * 2U;
        ok = fwrite(ctx.preview, 1, preview_bytes, out) == preview_bytes;
        fclose(out);
        if (ok) {
            remove(SYSTEM_UI_GENERATED_PREVIEW_PATH);
            if (rename(tmp_path, SYSTEM_UI_GENERATED_PREVIEW_PATH) != 0) {
                remove(tmp_path);
                ok = false;
            }
        } else {
            remove(tmp_path);
        }
    } else {
        ok = false;
    }
    if (!ok) {
        ESP_LOGE(SYSTEM_UI_TAG, "generated preview write failed tmp=%s", tmp_path);
    }

cleanup:
    if (ctx.zs.state) {
        inflateEnd(&ctx.zs);
    }
    heap_caps_free(ctx.cur);
    heap_caps_free(ctx.prev);
    heap_caps_free(ctx.preview);
    if (file) {
        fclose(file);
    }
    return ok;
}

static void system_ui_chat_photo_fit_card(uint32_t width, uint32_t height)
{
    int32_t card_w = SYSTEM_UI_PHOTO_THUMB_W;
    if (width > 0 && height > 0) {
        card_w = (int32_t)(((uint64_t)SYSTEM_UI_PHOTO_THUMB_H * width) / height);
        if (card_w > SYSTEM_UI_PHOTO_THUMB_W) {
            card_w = SYSTEM_UI_PHOTO_THUMB_W;
        }
        if (card_w < 1) {
            card_w = 1;
        }
    }
    s_chat_photo_card_w = card_w;
    if (s_chat_photo_card) {
        lv_obj_set_size(s_chat_photo_card, card_w, SYSTEM_UI_PHOTO_THUMB_H);
        lv_obj_align(s_chat_photo_card, LV_ALIGN_BOTTOM_MID,
                     s_chat_photo_center_off, -SYSTEM_UI_PHOTO_CARD_BOTTOM_GAP);
    }
}

static void system_ui_chat_generated_show_locked(const char *path)
{
    uint32_t preview_w = 0;
    uint32_t preview_h = 0;

    if (!s_chat_photo_card || !s_chat_photo_img || !path || path[0] != '/') {
        return;
    }

    if (system_ui_chat_generated_make_preview(path, &preview_w, &preview_h) &&
        system_ui_chat_photo_load_raw_path_wh(SYSTEM_UI_GENERATED_PREVIEW_PATH,
                                              preview_w, preview_h)) {
        system_ui_chat_photo_fit_card(preview_w, preview_h);
        lv_obj_clear_flag(s_chat_photo_card, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_chat_photo_card);
        s_chat_photo_shown_at = lv_tick_get();
        if (s_chat_photo_viewer && !lv_obj_has_flag(s_chat_photo_viewer, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_move_foreground(s_chat_photo_viewer);
        }
        return;
    }

    if (strlen(path) + 3 > sizeof(s_chat_photo_file_src)) {
        return;
    }
    system_ui_chat_photo_fit_card(0, 0);
    snprintf(s_chat_photo_file_src, sizeof(s_chat_photo_file_src), "A:%s", path);
    s_chat_photo_file_mode = true;
    lv_image_set_src(s_chat_photo_img, s_chat_photo_file_src);
    if (s_chat_photo_viewer_img && s_chat_photo_viewer &&
        !lv_obj_has_flag(s_chat_photo_viewer, LV_OBJ_FLAG_HIDDEN)) {
        lv_image_set_src(s_chat_photo_viewer_img, s_chat_photo_file_src);
    }
    lv_obj_clear_flag(s_chat_photo_card, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_chat_photo_card);
    s_chat_photo_shown_at = lv_tick_get();
}

static void system_ui_chat_generated_poll_locked(void)
{
    long size = 0;
    time_t mtime = 0;
    char path[256];

    if (!system_ui_chat_generated_stat(&size, &mtime)) {
        return;
    }
    if (!s_chat_gen_have_baseline) {
        s_chat_gen_last_size = size;
        s_chat_gen_last_mtime = mtime;
        s_chat_gen_have_baseline = true;
        return;
    }
    if (size == s_chat_gen_last_size && mtime == s_chat_gen_last_mtime) {
        return;
    }
    ESP_LOGI(SYSTEM_UI_TAG, "generated signal changed size=%ld mtime=%ld", size, (long)mtime);
    if (!system_ui_chat_generated_read_path(path, sizeof(path))) {
        return;
    }
    s_chat_gen_last_size = size;
    s_chat_gen_last_mtime = mtime;
    system_ui_chat_generated_show_locked(path);
}

static void system_ui_chat_photo_prime_locked(void)
{
    s_chat_photo_last_size = 0;
    s_chat_photo_last_mtime = 0;
    s_chat_photo_pending_size = 0;
    s_chat_photo_pending_mtime = 0;
    s_chat_photo_pending_count = 0;
    (void)system_ui_chat_photo_stat(&s_chat_photo_last_size, &s_chat_photo_last_mtime);
    s_chat_photo_have_baseline = true;
    s_chat_gen_last_size = 0;
    s_chat_gen_last_mtime = 0;
    s_chat_gen_have_baseline = false;
    (void)system_ui_chat_generated_stat(&s_chat_gen_last_size, &s_chat_gen_last_mtime);
    s_chat_gen_have_baseline = true;
}

static void system_ui_chat_photo_show_locked(long size)
{
    (void)size;
    if (!s_chat_photo_card) {
        return;
    }
    if (!system_ui_chat_photo_load_raw_path(SYSTEM_UI_CAMERA_PATH)) {
        return;
    }
    system_ui_chat_photo_fit_card(SYSTEM_UI_CAMERA_RAW_WIDTH, SYSTEM_UI_CAMERA_RAW_HEIGHT);

    lv_obj_clear_flag(s_chat_photo_card, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_chat_photo_card);
    s_chat_photo_shown_at = lv_tick_get();
    if (s_chat_photo_viewer && !lv_obj_has_flag(s_chat_photo_viewer, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_move_foreground(s_chat_photo_viewer);
    }
}

static void system_ui_chat_photo_poll_locked(void)
{
    long size = 0;
    time_t mtime = 0;
    if (!system_ui_chat_photo_stat(&size, &mtime)) {
        s_chat_photo_pending_size = 0;
        s_chat_photo_pending_mtime = 0;
        s_chat_photo_pending_count = 0;
        return;
    }
    if (!s_chat_photo_have_baseline) {
        s_chat_photo_last_size = size;
        s_chat_photo_last_mtime = mtime;
        s_chat_photo_have_baseline = true;
        return;
    }
    if (size == s_chat_photo_last_size && mtime == s_chat_photo_last_mtime) {
        s_chat_photo_pending_size = 0;
        s_chat_photo_pending_mtime = 0;
        s_chat_photo_pending_count = 0;
        return;
    }
    if (size <= 0) {
        s_chat_photo_pending_size = 0;
        s_chat_photo_pending_mtime = 0;
        s_chat_photo_pending_count = 0;
        return;
    }

    /* A camera capture writes a complete JPEG first; require the same size and
     * mtime across consecutive polls before handing the path to LVGL. Loading
     * a partially written JPEG can fault inside the decoder. */
    if (size != s_chat_photo_pending_size || mtime != s_chat_photo_pending_mtime) {
        s_chat_photo_pending_size = size;
        s_chat_photo_pending_mtime = mtime;
        s_chat_photo_pending_count = 0;
        return;
    }
    if (s_chat_photo_pending_count < SYSTEM_UI_PHOTO_STABLE_POLLS) {
        s_chat_photo_pending_count++;
        return;
    }
    if (!system_ui_chat_photo_is_complete_raw(size)) {
        s_chat_photo_pending_count = 0;
        return;
    }

    s_chat_photo_last_size = size;
    s_chat_photo_last_mtime = mtime;
    s_chat_photo_pending_size = 0;
    s_chat_photo_pending_mtime = 0;
    s_chat_photo_pending_count = 0;
    system_ui_chat_photo_show_locked(size);
}

static void system_ui_chat_photo_tick_locked(void)
{
    s_chat_photo_poll_tick++;
    if (s_chat_photo_poll_tick >= SYSTEM_UI_PHOTO_POLL_TICKS) {
        s_chat_photo_poll_tick = 0;
        system_ui_chat_photo_poll_locked();
        system_ui_chat_generated_poll_locked();
    }

    if (s_chat_photo_card && !lv_obj_has_flag(s_chat_photo_card, LV_OBJ_FLAG_HIDDEN) &&
        lv_tick_elaps(s_chat_photo_shown_at) >= SYSTEM_UI_PHOTO_CARD_VISIBLE_MS) {
        ESP_LOGI(SYSTEM_UI_TAG, "chat photo auto hide elapsed=%lu",
                 (unsigned long)lv_tick_elaps(s_chat_photo_shown_at));
        lv_obj_add_flag(s_chat_photo_card, LV_OBJ_FLAG_HIDDEN);
    }
}

static void system_ui_chat_photo_viewer_open_locked(void)
{
    if (!s_chat_photo_viewer || !s_chat_photo_viewer_img) {
        return;
    }
    if (s_chat_photo_file_mode) {
        lv_image_set_src(s_chat_photo_viewer_img, s_chat_photo_file_src);
    } else if (s_chat_photo_pixels) {
        lv_image_set_src(s_chat_photo_viewer_img, &s_chat_photo_dsc);
    } else {
        return;
    }
    lv_obj_remove_flag(s_chat_photo_viewer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_chat_photo_viewer);
}

static void system_ui_chat_photo_viewer_close_locked(void)
{
    if (!s_chat_photo_viewer) {
        return;
    }
    lv_obj_add_flag(s_chat_photo_viewer, LV_OBJ_FLAG_HIDDEN);
    if (s_chat_photo_card &&
        lv_tick_elaps(s_chat_photo_shown_at) < SYSTEM_UI_PHOTO_CARD_VISIBLE_MS) {
        lv_obj_remove_flag(s_chat_photo_card, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_chat_photo_card);
    }
}

static void system_ui_chat_photo_viewer_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
        system_ui_chat_photo_viewer_close_locked();
    }
}

static void system_ui_chat_photo_img_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
        return;
    }
    if (s_chat_photo_swiped) {
        s_chat_photo_swiped = false;
        return;
    }
    if (s_chat_photo_viewer && !lv_obj_has_flag(s_chat_photo_viewer, LV_OBJ_FLAG_HIDDEN)) {
        system_ui_chat_photo_viewer_close_locked();
    } else {
        system_ui_chat_photo_viewer_open_locked();
    }
}

static void system_ui_chat_photo_hide_locked(void)
{
    if (s_chat_photo_card) {
        lv_obj_add_flag(s_chat_photo_card, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_chat_photo_viewer) {
        lv_obj_add_flag(s_chat_photo_viewer, LV_OBJ_FLAG_HIDDEN);
    }
}

static void system_ui_chat_photo_press_cb(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    lv_indev_t *indev = lv_indev_active();

    if (code == LV_EVENT_PRESSED) {
        s_chat_photo_press_valid = indev != NULL;
        s_chat_photo_swiped = false;
        if (indev) {
            lv_indev_get_point(indev, &s_chat_photo_press_point);
        }
        return;
    }
    if (!s_chat_photo_press_valid || !indev) {
        return;
    }
    if (code == LV_EVENT_PRESSING && !s_chat_photo_swiped) {
        lv_point_t point = {0};
        lv_indev_get_point(indev, &point);
        if (s_chat_photo_press_point.x - point.x >= 45) {
            s_chat_photo_swiped = true;
            ESP_LOGI(SYSTEM_UI_TAG, "chat photo swiped left");
            system_ui_chat_photo_hide_locked();
        }
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        s_chat_photo_press_valid = false;
    }
}

static void system_ui_chat_photo_gesture_cb(lv_event_t *event)
{
    lv_indev_t *indev;

    if (lv_event_get_code(event) != LV_EVENT_GESTURE) {
        return;
    }
    indev = lv_indev_active();
    if (indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_LEFT) {
        return;
    }
    if (s_chat_photo_card) {
        lv_obj_add_flag(s_chat_photo_card, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_chat_photo_viewer) {
        lv_obj_add_flag(s_chat_photo_viewer, LV_OBJ_FLAG_HIDDEN);
    }
}

static void system_ui_chat_photo_create_locked(lv_obj_t *tile, int32_t stage_w, int32_t stage_x)
{
    s_chat_photo_card_w = SYSTEM_UI_PHOTO_THUMB_W;
    s_chat_photo_card = lv_obj_create(tile);
    if (!s_chat_photo_card) {
        return;
    }

    lv_obj_set_size(s_chat_photo_card, s_chat_photo_card_w, SYSTEM_UI_PHOTO_THUMB_H);
    lv_obj_set_style_radius(s_chat_photo_card, 0, 0);
    lv_obj_set_style_bg_opa(s_chat_photo_card, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_chat_photo_card, 0, 0);
    lv_obj_set_style_pad_all(s_chat_photo_card, 0, 0);
    lv_obj_clear_flag(s_chat_photo_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_chat_photo_card, LV_OBJ_FLAG_CLICKABLE);
    /* Keep the thumbnail centered on the emoji's horizontal axis; the card
     * width follows the source aspect ratio, so anchor by mid rather than
     * by the left edge. */
    int32_t card_center_x = stage_x + stage_w / 2;
    int32_t parent_center_x = lv_obj_get_width(tile) / 2;
    s_chat_photo_center_off = card_center_x - parent_center_x;
    lv_obj_align(s_chat_photo_card, LV_ALIGN_BOTTOM_MID,
                 s_chat_photo_center_off, -SYSTEM_UI_PHOTO_CARD_BOTTOM_GAP);
    lv_obj_add_flag(s_chat_photo_card, LV_OBJ_FLAG_HIDDEN);

    s_chat_photo_img = lv_image_create(s_chat_photo_card);
    if (s_chat_photo_img) {
        lv_obj_set_size(s_chat_photo_img, LV_PCT(100), LV_PCT(100));
        lv_obj_align(s_chat_photo_img, LV_ALIGN_CENTER, 0, 0);
        lv_obj_set_style_radius(s_chat_photo_img, 10, 0);
        lv_obj_set_style_clip_corner(s_chat_photo_img, true, 0);
        lv_obj_set_style_bg_color(s_chat_photo_img, system_ui_color(SYSTEM_UI_COLOR_LINE), 0);
        lv_obj_set_style_bg_opa(s_chat_photo_img, LV_OPA_COVER, 0);
        lv_image_set_inner_align(s_chat_photo_img, LV_IMAGE_ALIGN_CONTAIN);
        lv_obj_add_flag(s_chat_photo_img, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(s_chat_photo_img, system_ui_chat_photo_img_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_add_event_cb(s_chat_photo_img, system_ui_chat_photo_press_cb, LV_EVENT_PRESSED, NULL);
        lv_obj_add_event_cb(s_chat_photo_img, system_ui_chat_photo_press_cb, LV_EVENT_PRESSING, NULL);
        lv_obj_add_event_cb(s_chat_photo_img, system_ui_chat_photo_press_cb, LV_EVENT_RELEASED, NULL);
        lv_obj_add_event_cb(s_chat_photo_img, system_ui_chat_photo_press_cb, LV_EVENT_PRESS_LOST, NULL);
        lv_obj_add_event_cb(s_chat_photo_img, system_ui_chat_photo_gesture_cb, LV_EVENT_GESTURE, NULL);
    }

    s_chat_photo_viewer = lv_obj_create(tile);
    if (s_chat_photo_viewer) {
        lv_obj_set_size(s_chat_photo_viewer, LV_PCT(100), LV_PCT(100));
        lv_obj_align(s_chat_photo_viewer, LV_ALIGN_CENTER, 0, 0);
        lv_obj_set_style_radius(s_chat_photo_viewer, 0, 0);
        lv_obj_set_style_bg_color(s_chat_photo_viewer, lv_color_hex(0x000000), 0);
        lv_obj_set_style_bg_opa(s_chat_photo_viewer, LV_OPA_90, 0);
        lv_obj_set_style_border_width(s_chat_photo_viewer, 0, 0);
        lv_obj_set_style_pad_all(s_chat_photo_viewer, 0, 0);
        lv_obj_clear_flag(s_chat_photo_viewer, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(s_chat_photo_viewer, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(s_chat_photo_viewer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(s_chat_photo_viewer, system_ui_chat_photo_viewer_cb,
                            LV_EVENT_CLICKED, NULL);

        s_chat_photo_viewer_img = lv_image_create(s_chat_photo_viewer);
        if (s_chat_photo_viewer_img) {
            lv_obj_set_size(s_chat_photo_viewer_img, LV_PCT(100), LV_PCT(100));
            lv_obj_align(s_chat_photo_viewer_img, LV_ALIGN_CENTER, 0, 0);
            lv_obj_clear_flag(s_chat_photo_viewer_img, LV_OBJ_FLAG_CLICKABLE);
            lv_image_set_inner_align(s_chat_photo_viewer_img, LV_IMAGE_ALIGN_CONTAIN);
        }
    }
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
    system_ui_chat_photo_tick_locked();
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
    lv_obj_update_layout(tile);

    s_chat_status = lv_label_create(tile);
    ESP_RETURN_ON_FALSE(s_chat_status != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create chat status failed");
    lv_label_set_text(s_chat_status, system_ui_chat_state_text(0));
    lv_obj_set_style_text_color(s_chat_status, system_ui_color(system_ui_chat_state_color(0)), 0);
    system_ui_apply_font(s_chat_status);
    lv_obj_align_to(s_chat_status, title, LV_ALIGN_OUT_RIGHT_MID, 10, 0);

    int32_t stage_w = system_ui_clamp_i32(width * 29 / 100, 180, 250);
    int32_t stage_x = margin;
    int32_t stage_y = header_y + 44;
    int32_t stage_h = height - stage_y - SYSTEM_UI_CHAT_EDGE_GAP;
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

    uint16_t emoji_scale = (uint16_t)system_ui_clamp_i32((stage_w - 12) * 256 / 200, 180, 288);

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
    int32_t chat_w = width - chat_x - SYSTEM_UI_CHAT_EDGE_GAP;
    int32_t chat_h = stage_h;
    if (chat_w < 120) {
        chat_x = stage_x + stage_w + 6;
        chat_w = width - chat_x - SYSTEM_UI_CHAT_EDGE_GAP;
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

    /* Transient camera preview: it lives on the left stage, never in the
     * message list, and hides itself after a few seconds. */
    system_ui_chat_photo_create_locked(tile, stage_w, stage_x);
    system_ui_chat_photo_prime_locked();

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
    s_chat_photo_card = NULL;
    s_chat_photo_img = NULL;
    s_chat_photo_viewer = NULL;
    s_chat_photo_viewer_img = NULL;
    s_chat_photo_file_mode = false;
    s_chat_photo_file_src[0] = '\0';
    s_chat_photo_have_baseline = false;
    s_chat_photo_last_mtime = 0;
    s_chat_photo_last_size = 0;
    s_chat_photo_pending_mtime = 0;
    s_chat_photo_pending_size = 0;
    s_chat_photo_pending_count = 0;
    s_chat_photo_poll_tick = 0;
    s_chat_photo_shown_at = 0;
    s_chat_gen_last_size = 0;
    s_chat_gen_last_mtime = 0;
    s_chat_gen_have_baseline = false;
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
