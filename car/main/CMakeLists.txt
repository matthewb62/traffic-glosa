idf_component_register(
    SRCS
        "main.c"
        "predict_model.c"
        "sensor.c"
        "predict.c"
        "indicator.c"
        "reset_button.c"
        # espnow_rx.c is added at the connected-mode step.
    INCLUDE_DIRS "."
    REQUIRES
        common
        esp_driver_gpio
        esp_adc
        esp_timer
)
