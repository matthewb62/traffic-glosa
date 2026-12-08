# The `common` component: the wire protocol, the serial link, the MQTT/WiFi
# link, control-loop timing instrumentation, the stats reporter and the buzzer
# primitive. Both board projects pull this in via EXTRA_COMPONENT_DIRS.
idf_component_register(
    SRCS
        "protocol.c"
        "comms.c"
        "mqtt_link.c"
        "timing.c"
        "rtstats.c"
        "buzzer.c"
    INCLUDE_DIRS
        "include"
    REQUIRES
        # Public: these appear in our public headers.
        esp_driver_uart
        esp_driver_ledc
        esp_timer
    PRIV_REQUIRES
        # Private: implementation only.
        esp_wifi
        esp_netif
        esp_event
        nvs_flash
        esp_driver_gpio
)
