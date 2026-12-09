/*
 * mqtt_link.c -- WiFi bring-up for both boards, and (not yet) MQTT.
 *
 * WHAT IS IMPLEMENTED: WiFi. This module is the single owner of WiFi
 * bring-up on both boards, as docs/DESIGN.md section 9 specifies, and it
 * starts the driver in STA mode EVEN WITH NO CREDENTIALS CONFIGURED, because
 * ESP-NOW needs the WiFi driver running either way. Call it before any
 * espnow_* module.
 *
 * WHAT IS NOT: the MQTT client itself. The CS4447 broker address, credentials
 * and topic naming are still TBD from the lecturer, so rather than ship code
 * nobody has watched connect, the publish path is still a no-op and
 * mqtt_link_mqtt_up() still returns false. comms.c already calls
 * mqtt_link_publish() for every line it transmits and the heartbeat already
 * reports the link state, so finishing this touches only this file. What goes
 * here: connect using the Kconfig values, publish to
 * cs4447/<team>/<dev>/telemetry, subscribe to .../cmd and feed arriving
 * commands into the same cmd_q the serial RX task uses, a 64-message ring
 * buffer while offline (oldest dropped) flushed on reconnect, and reconnect
 * with backoff -- all in one task at priority 3 on core 0.
 *
 * Everything here runs on core 0. None of it can disturb the control loop on
 * core 1, which is the whole point of the core split.
 */

#include "mqtt_link.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

#include "sdkconfig.h"

static const char *TAG = "mqtt_link";

static bool s_wifi_up;          /* associated and holding an IP */
static bool s_wifi_started;     /* driver running (true even when offline) */
static int  s_retries;

bool mqtt_link_wifi_up(void) { return s_wifi_up; }
bool mqtt_link_mqtt_up(void) { return false; }   /* no client yet */

void mqtt_link_publish(const char *json, size_t len)
{
    /* Called from the comms tx task for every line, so it must stay cheap and
     * must never block. Dropped on the floor until the client exists. */
    (void)json;
    (void)len;
}

/* --------------------------------------------------------------- events    */

/*
 * WiFi/IP events, dispatched on the esp_event task (core 0).
 *
 * The reconnect policy is deliberately simple and endless: a dropped
 * association retries for ever with a bounded delay. The board is a traffic
 * light -- there is no point at which giving up on the network is the right
 * answer, and the control loop does not care either way.
 */
static void on_wifi_event(void *arg, esp_event_base_t base,
                          int32_t id, void *data)
{
    (void)arg;
    (void)data;

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
        return;
    }

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_wifi_up = false;

        /* Log only the first few, then go quiet. An AP that is switched off
         * would otherwise fill the serial link -- which is shared with the
         * protocol -- with one line every couple of seconds for the rest of
         * the demo. */
        if (s_retries < CONFIG_GLOSA_WIFI_MAX_RETRY) {
            ESP_LOGW(TAG, "wifi disconnected, retrying");
        } else if (s_retries == CONFIG_GLOSA_WIFI_MAX_RETRY) {
            ESP_LOGW(TAG, "wifi still down; retrying quietly from here on");
        }
        s_retries++;

        vTaskDelay(pdMS_TO_TICKS(2000));
        esp_wifi_connect();
        return;
    }

    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = (const ip_event_got_ip_t *)data;
        s_wifi_up = true;
        s_retries = 0;
        ESP_LOGI(TAG, "wifi up, ip " IPSTR, IP2STR(&e->ip_info.ip));
        return;
    }
}

/* ------------------------------------------------------------------ start  */

void mqtt_link_start(QueueHandle_t cmd_q, const char *dev)
{
    (void)cmd_q;   /* used once the MQTT client lands */
    (void)dev;

    if (s_wifi_started) {
        return;
    }

    /* NVS: the WiFi driver keeps calibration data here. A fresh or
     * repartitioned flash comes back NO_FREE_PAGES, which is recoverable by
     * erasing -- worth handling, because it otherwise bricks the first boot
     * after a partition change. */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    const wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));

    /* Keep the config in RAM. Writing the SSID to flash on every boot is
     * pointless here and it is one less place a credential can persist. */
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));

    const char *ssid = CONFIG_GLOSA_WIFI_SSID;
    const bool  have_creds = (ssid[0] != '\0');

    if (have_creds) {
        ESP_ERROR_CHECK(esp_event_handler_instance_register(
            WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL, NULL));
        ESP_ERROR_CHECK(esp_event_handler_instance_register(
            IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi_event, NULL, NULL));

        wifi_config_t wc = { 0 };
        strncpy((char *)wc.sta.ssid, ssid, sizeof(wc.sta.ssid) - 1);
        strncpy((char *)wc.sta.password, CONFIG_GLOSA_WIFI_PASSWORD,
                sizeof(wc.sta.password) - 1);
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    }

    ESP_ERROR_CHECK(esp_wifi_start());
    s_wifi_started = true;

    if (!have_creds) {
        /*
         * No credentials: say so ONCE and carry on. Nothing else on the board
         * is affected -- this is spec requirement 6, that control keeps
         * working whether or not the host or network is there.
         *
         * The driver is still started, and we pin the channel, because
         * ESP-NOW only reaches peers on the SAME channel. With no AP to
         * follow, both boards sit on CONFIG_GLOSA_ESPNOW_CHANNEL and
         * connected mode works with no infrastructure at all -- which is how
         * it will be demonstrated. Once WiFi credentials ARE set, the channel
         * is the AP's instead, so BOTH boards must join the same AP or
         * ESP-NOW will go quiet. That trap is documented in the README.
         */
        ESP_ERROR_CHECK(esp_wifi_set_channel(CONFIG_GLOSA_ESPNOW_CHANNEL,
                                             WIFI_SECOND_CHAN_NONE));
        ESP_LOGI(TAG, "no wifi credentials: offline, driver up on channel %d "
                      "for ESP-NOW", CONFIG_GLOSA_ESPNOW_CHANNEL);
    } else {
        ESP_LOGI(TAG, "wifi starting, ssid set via menuconfig");
    }
}
