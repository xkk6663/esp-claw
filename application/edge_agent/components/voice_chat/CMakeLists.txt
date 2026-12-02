idf_component_register(
    SRCS "voice_chat.c"
    INCLUDE_DIRS "include"
    REQUIRES app_config
             app_claw
             claw_core
             claw_cap
             audio_hub
             audio_playback
             esp_http_client
             esp_websocket_client
             espressif__cjson
             mbedtls
             esp_driver_gpio
)
