/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "cap_lua.h"
#include "cap_lua_internal.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lauxlib.h"
#include "lua.h"

#define APP_CONTROL_REGISTRY_KEY "esp_claw.app_control"
#define APP_CONTROL_MAX_ACTIONS_PER_CALL 4

static int app_control_register(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_pushvalue(L, 1);
    lua_setfield(L, LUA_REGISTRYINDEX, APP_CONTROL_REGISTRY_KEY);
    return 0;
}

static int app_control_process(lua_State *L)
{
    int timeout_ms = (int)luaL_optinteger(L, 1, 0);
    const char *job_id = cap_lua_runtime_job_id(L);
    if (!job_id) {
        return luaL_error(L, "app_control.process must run inside a Lua app job");
    }

    lua_getfield(L, LUA_REGISTRYINDEX, APP_CONTROL_REGISTRY_KEY);
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        lua_pushinteger(L, 0);
        return 1;
    }
    int actions_idx = lua_gettop(L);

    int processed = 0;
    TickType_t start = xTaskGetTickCount();
    while (processed < APP_CONTROL_MAX_ACTIONS_PER_CALL) {
        char action[CAP_LUA_APP_ACTION_MAX];
        char args[CAP_LUA_APP_ARGS_MAX];
        if (!cap_lua_async_app_action_take(job_id, action, sizeof(action),
                                           args, sizeof(args))) {
            break;
        }
        processed++;

        lua_getfield(L, actions_idx, action);
        if (!lua_isfunction(L, -1)) {
            lua_pop(L, 1);
            char msg[64];
            snprintf(msg, sizeof(msg), "unknown app action '%s'", action);
            cap_lua_async_app_action_complete(job_id, false, msg);
            continue;
        }

        if (args[0]) {
            lua_pushstring(L, args);
        } else {
            lua_pushnil(L);
        }
        int rc = lua_pcall(L, 1, 1, 0);
        if (rc != LUA_OK) {
            const char *err = lua_tostring(L, -1);
            cap_lua_async_app_action_complete(job_id, false, err);
            lua_pop(L, 1);
        } else if (lua_isstring(L, -1)) {
            const char *result = lua_tostring(L, -1);
            cap_lua_async_app_action_complete(job_id, true, result);
            lua_pop(L, 1);
        } else {
            cap_lua_async_app_action_complete(job_id, false,
                                              "app action must return a string");
            lua_pop(L, 1);
        }

        if (timeout_ms > 0) {
            TickType_t elapsed = xTaskGetTickCount() - start;
            if ((int)(elapsed * portTICK_PERIOD_MS) >= timeout_ms) {
                break;
            }
        }
    }

    lua_pop(L, 1);
    lua_pushinteger(L, processed);
    return 1;
}

static const luaL_Reg app_control_funcs[] = {
    { "register", app_control_register },
    { "process", app_control_process },
    { NULL, NULL },
};

int luaopen_app_control(lua_State *L)
{
    luaL_newlib(L, app_control_funcs);
    return 1;
}
