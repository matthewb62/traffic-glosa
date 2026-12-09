idf_component_register(
    SRCS
        "main.c"
        "predict_model.c"
        "sensor.c"
        "predict.c"
        "indicator.c"
        "reset_button.c"
        "espnow_rx.c"
    INCLUDE_DIRS "."
    REQUIRES
        common
        esp_driver_gpio
        esp_adc
        esp_timer
        esp_wifi      # ESP-NOW lives in the esp_wifi component
)
