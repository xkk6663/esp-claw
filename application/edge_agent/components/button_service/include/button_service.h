#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BTN_ID_SET = 0,
    BTN_ID_MODE,
    BTN_ID_VOLDOWN,
    BTN_ID_VOLUP,
    BTN_ID_NUM,
} btn_id_t;

typedef enum {
    BTN_EVT_PRESS_DOWN = 0,
    BTN_EVT_PRESS_UP,
    BTN_EVT_SINGLE_CLICK,
    BTN_EVT_LONG_PRESS,
    BTN_EVT_PRESS_END,
} btn_evt_t;

typedef void (*btn_evt_cb_t)(btn_id_t id, btn_evt_t evt);

esp_err_t button_service_init(void);
void button_service_set_evt_cb(btn_evt_cb_t cb);
void button_service_deinit(void);

#ifdef __cplusplus
}
#endif
