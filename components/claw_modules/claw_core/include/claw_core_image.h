/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "claw_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Generate one image through the configured OpenAI-compatible Images API and
 * save it to a local path. The final path is reported because the encoder may
 * change the file extension to match the returned bytes.
 */
esp_err_t claw_core_image_generate(claw_core_handle_t core,
                                   const char *prompt,
                                   const char *save_path,
                                   char **out_path,
                                   char **out_error_message);

#ifdef __cplusplus
}
#endif
