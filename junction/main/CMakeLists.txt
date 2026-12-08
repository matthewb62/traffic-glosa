idf_component_register(
    SRCS
        "main.c"
        "lights_fsm.c"
        "lights.c"
        "pedestrian.c"
        "buzzer_pattern.c"
        "espnow_tx.c"
        "load.c"
    INCLUDE_DIRS "."
    REQUIRES
        common
        esp_driver_gpio
        esp_timer
        esp_wifi
)
