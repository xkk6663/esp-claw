/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_ui_private.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_paths.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *system_ui_skip_fs_prefix(const char *path)
{
    if (!path) {
        return NULL;
    }
    if (((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
            path[1] == ':') {
        path += 2;
    }
    while (*path == '/' || *path == '\\') {
        path++;
    }
    return path;
}

static esp_err_t system_ui_to_vfs_path(claw_path_root_t root, const char *path, char *out, size_t out_size)
{
    const char *rel = system_ui_skip_fs_prefix(path);

    ESP_RETURN_ON_FALSE(rel && rel[0], ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "fs path is empty");
    return claw_paths_join(root, rel, out, out_size);
}

static esp_err_t system_ui_read_font_file(const char *vfs_path, uint8_t **out_data, size_t *out_size)
{
    FILE *fp;
    long file_size;
    uint8_t *data;
    size_t read_len;

    ESP_RETURN_ON_FALSE(out_data && out_size, ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "font output missing");
    fp = fopen(vfs_path, "rb");
    if (!fp) {
        return ESP_ERR_NOT_FOUND;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        ESP_LOGW(SYSTEM_UI_TAG, "ui font size seek failed: %s", vfs_path);
        return ESP_FAIL;
    }
    file_size = ftell(fp);
    if (file_size <= 0) {
        fclose(fp);
        ESP_LOGW(SYSTEM_UI_TAG, "ui font empty file: %s", vfs_path);
        return ESP_ERR_INVALID_SIZE;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        ESP_LOGW(SYSTEM_UI_TAG, "ui font rewind failed: %s", vfs_path);
        return ESP_FAIL;
    }

    data = (uint8_t *)heap_caps_malloc((size_t)file_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!data) {
        data = (uint8_t *)heap_caps_malloc((size_t)file_size, MALLOC_CAP_8BIT);
    }
    if (!data) {
        fclose(fp);
        ESP_LOGW(SYSTEM_UI_TAG, "ui font allocation failed: %ld bytes", file_size);
        return ESP_ERR_NO_MEM;
    }

    read_len = fread(data, 1, (size_t)file_size, fp);
    fclose(fp);
    if (read_len != (size_t)file_size) {
        free(data);
        ESP_LOGW(SYSTEM_UI_TAG, "ui font read failed: %s, read=%lu size=%ld",
                 vfs_path, (unsigned long)read_len, file_size);
        return ESP_FAIL;
    }

    *out_data = data;
    *out_size = (size_t)file_size;
    ESP_LOGI(SYSTEM_UI_TAG, "ui font data loaded: %s, size=%lu",
             vfs_path, (unsigned long)*out_size);
    return ESP_OK;
}

static esp_err_t system_ui_read_font_data(const char *font_path, uint8_t **out_data, size_t *out_size)
{
    char vfs_path[SYSTEM_UI_PATH_MAX] = {0};
    esp_err_t data_ret;

    ESP_RETURN_ON_FALSE(out_data && out_size, ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "font output missing");
    *out_data = NULL;
    *out_size = 0;

    ESP_RETURN_ON_ERROR(system_ui_to_vfs_path(CLAW_PATH_DATA, font_path, vfs_path, sizeof(vfs_path)),
                        SYSTEM_UI_TAG, "resolve ui font data path failed");
    data_ret = system_ui_read_font_file(vfs_path, out_data, out_size);
    if (data_ret != ESP_ERR_NOT_FOUND) {
        return data_ret;
    }

    ESP_RETURN_ON_ERROR(system_ui_to_vfs_path(CLAW_PATH_SYSTEM, font_path, vfs_path, sizeof(vfs_path)),
                        SYSTEM_UI_TAG, "resolve ui font system path failed");
    return system_ui_read_font_file(vfs_path, out_data, out_size);
}

#if LV_USE_TINY_TTF
/* Append a non-empty, not-yet-listed font path to the candidate list. */
static void system_ui_add_font_candidate(const char **list, size_t *count, size_t max,
                                         const char *path)
{
    if (!path || !path[0]) {
        return;
    }
    for (size_t i = 0; i < *count; i++) {
        if (strcmp(list[i], path) == 0) {
            return;
        }
    }
    if (*count < max) {
        list[(*count)++] = path;
    }
}

/*
 * Stream the font from its file on the DATA root (SD card or flash FATFS).
 * The old data loader copied the whole TTF into PSRAM, which caps the usable
 * font at the 1.2 MB baked fallback. The full CN/JP/KR font is ~8.2 MB, so
 * tiny_ttf's file mode is required to get full coverage without spending most
 * of PSRAM on a byte-for-byte copy.
 */
static lv_font_t *system_ui_create_file_font(const char *font_path, uint32_t font_size)
{
#if LV_TINY_TTF_FILE_SUPPORT && LV_USE_FS_POSIX
    char vfs_path[SYSTEM_UI_PATH_MAX] = {0};
    char lv_path[SYSTEM_UI_PATH_MAX] = {0};

    for (int root = 0; root < 2; root++) {
        claw_path_root_t path_root = root == 0 ? CLAW_PATH_DATA : CLAW_PATH_SYSTEM;
        if (system_ui_to_vfs_path(path_root, font_path, vfs_path, sizeof(vfs_path)) != ESP_OK) {
            continue;
        }
        int written = snprintf(lv_path, sizeof(lv_path), "%c:%s",
                               (char)LV_FS_POSIX_LETTER, vfs_path);
        if (written <= 0 || (size_t)written >= sizeof(lv_path)) {
            continue;
        }
        lv_font_t *font = lv_tiny_ttf_create_file_ex(lv_path,
                                                     font_size,
                                                     LV_FONT_KERNING_NORMAL,
                                                     LV_TINY_TTF_CACHE_GLYPH_CNT);
        if (font) {
            ESP_LOGI(SYSTEM_UI_TAG, "ui font stream opened: %s", vfs_path);
            return font;
        }
    }
#else
    (void)font_path;
    (void)font_size;
#endif
    return NULL;
}

static bool system_ui_font_has_cjk_glyph(lv_font_t *font)
{
    lv_font_glyph_dsc_t dsc = {0};
    if (!font) {
        return false;
    }
    return lv_font_get_glyph_dsc(font, &dsc, 0x4E2D, 0) && !dsc.is_placeholder && dsc.gid.index != 0;
}

static lv_font_t *system_ui_create_data_font(const char *font_path, uint32_t font_size,
                                              uint8_t **ret_font_data, size_t *ret_font_data_size)
{
    uint8_t *font_data = NULL;
    size_t font_data_size = 0;

    if (system_ui_read_font_data(font_path, &font_data, &font_data_size) != ESP_OK) {
        return NULL;
    }

    lv_font_t *font = lv_tiny_ttf_create_data_ex(font_data,
                                                 font_data_size,
                                                 font_size,
                                                 LV_FONT_KERNING_NORMAL,
                                                 LV_TINY_TTF_CACHE_GLYPH_CNT);
    if (!font) {
        free(font_data);
        return NULL;
    }

    *ret_font_data = font_data;
    *ret_font_data_size = font_data_size;
    ESP_LOGW(SYSTEM_UI_TAG, "ui font loaded via RAM copy: %s (%lu bytes)",
             font_path, (unsigned long)font_data_size);
    return font;
}

static bool system_ui_create_font_pair_locked(const char *font_path, uint32_t font_size,
                                               uint32_t clock_font_size)
{
    uint8_t *font_data = NULL;
    size_t font_data_size = 0;
    int written;

    s_ui.font = system_ui_create_file_font(font_path, font_size);
    if (s_ui.font && !system_ui_font_has_cjk_glyph(s_ui.font)) {
        ESP_LOGW(SYSTEM_UI_TAG, "ui font file mode has no CJK glyph; retry from RAM: %s",
                 font_path);
        lv_tiny_ttf_destroy(s_ui.font);
        s_ui.font = NULL;
    }

    if (!s_ui.font) {
        s_ui.font = system_ui_create_data_font(font_path, font_size,
                                               &font_data, &font_data_size);
        if (!s_ui.font) {
            return false;
        }
        s_ui.font_data = font_data;
        s_ui.font_data_size = font_data_size;
    }

    if (!system_ui_font_has_cjk_glyph(s_ui.font)) {
        ESP_LOGE(SYSTEM_UI_TAG, "ui font has no CJK glyph after load: %s", font_path);
        lv_tiny_ttf_destroy(s_ui.font);
        s_ui.font = NULL;
        free(s_ui.font_data);
        s_ui.font_data = NULL;
        s_ui.font_data_size = 0;
        return false;
    }

    s_ui.clock_font = system_ui_create_file_font(font_path, clock_font_size);
    if (s_ui.clock_font && !system_ui_font_has_cjk_glyph(s_ui.clock_font)) {
        lv_tiny_ttf_destroy(s_ui.clock_font);
        s_ui.clock_font = NULL;
    }
    if (!s_ui.clock_font) {
        if (!s_ui.font_data) {
            s_ui.font_data = NULL;
            uint8_t *clock_data = NULL;
            size_t clock_data_size = 0;
            s_ui.clock_font = system_ui_create_data_font(font_path, clock_font_size,
                                                          &clock_data, &clock_data_size);
            if (s_ui.clock_font) {
                s_ui.font_data = clock_data;
                s_ui.font_data_size = clock_data_size;
            }
        } else {
            s_ui.clock_font = lv_tiny_ttf_create_data_ex(s_ui.font_data,
                                                         s_ui.font_data_size,
                                                         clock_font_size,
                                                         LV_FONT_KERNING_NORMAL,
                                                         LV_TINY_TTF_CACHE_GLYPH_CNT);
        }
    }
    if (!s_ui.clock_font) {
        ESP_LOGW(SYSTEM_UI_TAG, "ui clock font load failed: %s", font_path);
    }

    written = snprintf(s_ui.font_path, sizeof(s_ui.font_path), "%s",
                       system_ui_skip_fs_prefix(font_path));
    if (written <= 0 || (size_t)written >= sizeof(s_ui.font_path)) {
        snprintf(s_ui.font_path, sizeof(s_ui.font_path), "%s", font_path ? font_path : "");
    }
    return true;
}
#endif

void system_ui_create_font_locked(const char *font_path, uint32_t font_size)
{
#if LV_USE_TINY_TTF
    const char *candidates[4];
    size_t candidate_count = 0;
    uint32_t clock_font_size;

    if (font_size == 0) {
        font_size = SYSTEM_UI_DEFAULT_FONT_SIZE;
    }
    clock_font_size = (uint32_t)system_ui_clamp_i32(
        system_ui_short_side_from(s_ui.width, s_ui.height) * 22 / 100,
        48, SYSTEM_UI_CLOCK_FONT_SIZE);

    /*
     * Try the caller's path first, then the full CJK font, then a legacy
     * Simplified-Chinese file left on older SD cards, and finally the small
     * firmware-baked subset. Each candidate is resolved on the DATA root
     * (SD card or flash FATFS) before the SYSTEM root, so a board without an
     * SD card can still ship the font inside its storage partition.
     */
    system_ui_add_font_candidate(candidates, &candidate_count,
                                 sizeof(candidates) / sizeof(candidates[0]), font_path);
    system_ui_add_font_candidate(candidates, &candidate_count,
                                 sizeof(candidates) / sizeof(candidates[0]),
                                 SYSTEM_UI_DEFAULT_FONT_PATH);
    system_ui_add_font_candidate(candidates, &candidate_count,
                                 sizeof(candidates) / sizeof(candidates[0]),
                                 SYSTEM_UI_LEGACY_FONT_PATH);
    system_ui_add_font_candidate(candidates, &candidate_count,
                                 sizeof(candidates) / sizeof(candidates[0]),
                                 SYSTEM_UI_FALLBACK_FONT_PATH);

    for (size_t i = 0; i < candidate_count; i++) {
        if (system_ui_create_font_pair_locked(candidates[i], font_size, clock_font_size)) {
            break;
        }
        ESP_LOGW(SYSTEM_UI_TAG, "ui font candidate unavailable: %s", candidates[i]);
    }

    if (s_ui.font) {
        lv_obj_set_style_text_font(lv_layer_top(), s_ui.font, 0);
        ESP_LOGI(SYSTEM_UI_TAG, "ui font loaded: %s, size=%lu",
                 s_ui.font_path, (unsigned long)font_size);
    } else {
        ESP_LOGE(SYSTEM_UI_TAG, "ui font load failed after %u candidate(s)",
                 (unsigned int)candidate_count);
    }
#else
    (void)font_path;
    (void)font_size;
    ESP_LOGW(SYSTEM_UI_TAG, "ui font disabled: LVGL tiny_ttf file support is off");
#endif
}

void system_ui_destroy_font_locked(void)
{
#if LV_USE_TINY_TTF
    if (s_ui.clock_font) {
        lv_tiny_ttf_destroy(s_ui.clock_font);
        s_ui.clock_font = NULL;
    }
    if (s_ui.font) {
        lv_tiny_ttf_destroy(s_ui.font);
        s_ui.font = NULL;
    }
#endif
    free(s_ui.font_data);
    s_ui.font_data = NULL;
    s_ui.font_data_size = 0;
    s_ui.font_path[0] = '\0';
}
