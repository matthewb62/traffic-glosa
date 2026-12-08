/*
 * mqtt_link.c -- WiFi + MQTT.
 *
 * NOT IMPLEMENTED YET. This is the deliberate placeholder for the cloud step
 * (docs/DESIGN.md sections 2 and 7): the hardware is being brought up first,
 * and the CS4447 broker address, credentials and topic naming are still TBD.
 *
 * It exists as a real translation unit rather than as a gap in the build so
 * that comms.c can already be final. comms.c forwards every line it transmits
 * to mqtt_link_publish(), and the heartbeat already reports the link state;
 * when the real implementation lands, nothing outside this file changes.
 *
 * What goes here (unchanged from the design):
 *   - own WiFi bring-up for BOTH boards: NVS, the event loop, netif and WiFi
 *     in STA mode, started even when no credentials are configured, because
 *     ESP-NOW needs the driver running either way
 *   - connect using the Kconfig values; if they are empty, log once and stay
 *     offline without affecting anything else
 *   - publish to cs4447/<team>/<dev>/telemetry, subscribe to .../cmd and feed
 *     arriving commands into the same cmd_q the serial RX task uses
 *   - a 64-message ring buffer while offline, oldest dropped, flushed on
 *     reconnect
 *   - reconnect with backoff, all of it in one task at priority 3 on core 0
 *     so that none of it can disturb the control loop on core 1
 */

#include "mqtt_link.h"

#include "esp_log.h"

static const char *TAG = "mqtt_link";

void mqtt_link_start(QueueHandle_t cmd_q, const char *dev)
{
    (void)cmd_q;
    (void)dev;
    ESP_LOGI(TAG, "networking not built yet: running serial-only");
}

void mqtt_link_publish(const char *json, size_t len)
{
    /* Dropped on the floor for now. Called from the comms tx task for every
     * line, so it must stay cheap and must never block. */
    (void)json;
    (void)len;
}

bool mqtt_link_wifi_up(void) { return false; }
bool mqtt_link_mqtt_up(void) { return false; }
