idf_component_register(
    SRCS
        "main.c"
        "lights_fsm.c"
        "lights.c"
        "pedestrian.c"
        "buzzer_pattern.c"
        "load.c"
        # espnow_tx.c is added at the connected-mode step.
    INCLUDE_DIRS "."
    REQUIRES
        common
        esp_driver_gpio
        esp_timer
)
