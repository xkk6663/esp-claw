set(FRONTEND_SOURCE_DIR        "${CMAKE_CURRENT_LIST_DIR}/frontend_source")
set(FRONTEND_DIST_HTML_GZ      "${FRONTEND_SOURCE_DIR}/dist/index.html.gz")
set(FRONTEND_PUBLIC_FAVICON_ICO  "${FRONTEND_SOURCE_DIR}/public/favicon.ico")
set(PORTAL_HTML                "${CMAKE_CURRENT_LIST_DIR}/portal/portal.html")
set(SETUP_HTML                 "${CMAKE_CURRENT_LIST_DIR}/portal/setup.html")
set(CONSOLE_TLS_DIR            "${CMAKE_CURRENT_LIST_DIR}/../../../../secrets/tls")
set(CONSOLE_TLS_CERT           "${CONSOLE_TLS_DIR}/console.crt")
set(CONSOLE_TLS_KEY            "${CONSOLE_TLS_DIR}/console.key")
set(CONSOLE_TLS_GENERATOR      "${CMAKE_CURRENT_LIST_DIR}/../../../../tools/gen_console_cert.py")

if(CMAKE_HOST_WIN32)
    set(CONSOLE_TLS_PYTHON "$ENV{IDF_PYTHON_ENV_PATH}/Scripts/python.exe")
else()
    set(CONSOLE_TLS_PYTHON "$ENV{IDF_PYTHON_ENV_PATH}/bin/python")
endif()
if(NOT EXISTS "${CONSOLE_TLS_PYTHON}")
    find_program(CONSOLE_TLS_PYTHON NAMES python python3)
endif()
if(NOT CONSOLE_TLS_PYTHON)
    message(FATAL_ERROR "Python interpreter not found; export ESP-IDF first.")
endif()

execute_process(
    COMMAND "${CONSOLE_TLS_PYTHON}" "${CONSOLE_TLS_GENERATOR}" --out "${CONSOLE_TLS_DIR}"
    RESULT_VARIABLE CONSOLE_TLS_RESULT
    OUTPUT_VARIABLE CONSOLE_TLS_OUTPUT
    ERROR_VARIABLE CONSOLE_TLS_ERROR
)
if(NOT CONSOLE_TLS_RESULT EQUAL 0 OR NOT EXISTS "${CONSOLE_TLS_CERT}" OR NOT EXISTS "${CONSOLE_TLS_KEY}")
    message(FATAL_ERROR
        "\n"
        "Console TLS certificate is unavailable.\n"
        "${CONSOLE_TLS_OUTPUT}${CONSOLE_TLS_ERROR}\n"
        "Run manually:\n"
        "    python tools/gen_console_cert.py --out secrets/tls\n")
endif()
message(STATUS "Console TLS certificate ready: ${CONSOLE_TLS_CERT}")

if(NOT EXISTS "${FRONTEND_DIST_HTML_GZ}")
    message(FATAL_ERROR
        "\n"
        "Frontend bundle not found: ${FRONTEND_DIST_HTML_GZ}\n"
        "Build the SolidJS UI before running idf.py build, e.g.:\n"
        "    cd ${FRONTEND_SOURCE_DIR}\n"
        "    pnpm install --frozen-lockfile\n"
        "    pnpm run build\n")
endif()

set(http_server_srcs
    "http_server_core.c"
    "http_server_assets.c"
    "http_server_guard.c"
    "http_server_portal_api.c"
    "http_server_capabilities_api.c"
    "http_server_config_api.c"
    "http_server_lua_modules_api.c"
    "http_server_status_api.c"
    "http_server_screen_api.c"
    "http_server_files_api.c"
    "http_server_appstore_api.c"
    "http_server_wechat_api.c"
    "http_server_webim_api.c"
    "http_server_webim_sessions.c"
    "http_server_json.c"
    "http_server_utils.c"
)

set(http_server_requires
    app_config
    app_claw
    app_registry
    claw_cap
    display_service
    esp_driver_jpeg
    esp_http_server
    esp_https_server
    espressif__cjson
    wifi_manager
    heap
)

if(CONFIG_APP_CLAW_LUA_MODULE_HTTP_SERVER)
    list(APPEND http_server_srcs "http_server_lua_app_api.c")
    list(APPEND http_server_requires lua_module_http_server)
endif()

idf_component_register(
    SRCS
        ${http_server_srcs}
    INCLUDE_DIRS
        "include"
    EMBED_FILES
        "${FRONTEND_DIST_HTML_GZ}"
        "${FRONTEND_PUBLIC_FAVICON_ICO}"
        "${PORTAL_HTML}"
        "${SETUP_HTML}"
    EMBED_TXTFILES
        "${CONSOLE_TLS_CERT}"
        "${CONSOLE_TLS_KEY}"
    REQUIRES
        ${http_server_requires}
)

# Rebuild the component whenever the bundled UI asset changes on disk.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${FRONTEND_DIST_HTML_GZ}")

target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-missing-field-initializers)
