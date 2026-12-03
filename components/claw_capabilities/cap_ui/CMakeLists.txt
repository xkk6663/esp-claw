idf_component_register(
    SRCS "src/cap_ui.c"
    INCLUDE_DIRS "include"
    REQUIRES
        app_registry
        cap_lua
        claw_cap
        system_ui
        espressif__cjson
        freertos
)
