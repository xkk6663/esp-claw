idf_component_register(
    SRCS "button_service.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_adc espressif__button
)
