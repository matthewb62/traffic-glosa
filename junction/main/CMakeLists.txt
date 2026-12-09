idf_component_register(
    SRCS
        "main.c"
        "lights_fsm.c"
        "lights.c"
        "pedestrian.c"
        "buzzer_pattern.c"
        "load.c"
        "espnow_tx.c"
    INCLUDE_DIRS "."
    REQUIRES
        common
        esp_driver_gpio
        esp_timer
        esp_wifi      # ESP-NOW lives in the esp_wifi component
)
