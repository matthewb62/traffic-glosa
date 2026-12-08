/*
 * mqtt_link.h -- WiFi + MQTT, entirely on core 0 at a low priority so that
 * network work can never delay the control loop on core 1.
 *
 * Also the single owner of WiFi bring-up on both boards: it initialises NVS,
 * the event loop, netif and WiFi in STA mode even when no credentials are
 * configured, because ESP-NOW needs the WiFi driver running either way.
 * Call this before any espnow_* module.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

/* Bring up WiFi (always) and MQTT (only if CONFIG_GLOSA_MQTT_URI is set).
 * Commands arriving on the subscribed topic are parsed and pushed onto the
 * same cmd_q the serial RX task uses, so a command behaves identically
 * whichever way it arrived. */
void mqtt_link_start(QueueHandle_t cmd_q, const char *dev);

/* Publish one telemetry line. Called by the comms TX task for every message it
 * sends. If the broker is unreachable the line goes into a 64-entry ring
 * buffer (oldest dropped) and is flushed on reconnect. Never blocks. */
void mqtt_link_publish(const char *json, size_t len);

/* Link state for the heartbeat. */
bool mqtt_link_wifi_up(void);
bool mqtt_link_mqtt_up(void);
