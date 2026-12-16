/*
 * mqtt_link.c -- WiFi bring-up and the MQTT link, for both boards.
 *
 * WIFI. This module is the single owner of WiFi
 * bring-up on both boards, as docs/DESIGN.md section 9 specifies, and it
 * starts the driver in STA mode EVEN WITH NO CREDENTIALS CONFIGURED, because
 * ESP-NOW needs the WiFi driver running either way. Call it before any
 * espnow_* module.
 *
 * NOTHING ON THIS PATH IS FATAL. There is not a single ESP_ERROR_CHECK() in
 * this file, and that is deliberate: the board is a traffic light controller,
 * and spec requirement 4 says the real-time control must keep working
 * "regardless of what else the system is doing". A radio that will not
 * initialise is a reason to run without a radio, never a reason to stop
 * controlling the lights. So every call is checked, the first failure logs
 * once and abandons network bring-up, mqtt_link_wifi_up() keeps reporting
 * false in the heartbeat, and the lights carry on.
 *
 * MQTT. Every line comms.c sends to the host is also handed to
 * mqtt_link_publish(), which copies it into a 64-slot outbox and returns at
 * once. The "mqtt" task (priority 3, core 0) empties the outbox to
 * cs4447/<team>/<dev>/telemetry whenever the broker is connected. While it is
 * not, the outbox fills and the OLDEST line is dropped, so after an outage the
 * broker gets the most recent 64 lines. The same task reconnects with
 * exponential backoff (1 s doubling to 30 s), and does not try at all while
 * WiFi itself is down.
 *
 * Two tasks are involved. esp-mqtt runs its own task for the socket (pinned
 * to core 0 by sdkconfig.defaults, at the same priority 3); ours only moves
 * lines from the outbox to the client and decides when to reconnect. Keeping
 * the outbox ours, rather than esp-mqtt's heap-based one, is what makes it a
 * fixed 64 slots of static RAM that cannot grow during a long outage.
 *
 * Everything here runs on core 0. None of it can disturb the control loop on
 * core 1, which is the whole point of the core split.
 */

#include "mqtt_link.h"

#include <string.h>

#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "mqtt_client.h"
#include "nvs_flash.h"

#include "comms.h"
#include "protocol.h"
#include "sdkconfig.h"

static const char *TAG = "mqtt_link";

#define OUTBOX_SLOTS     64       /* DESIGN.md section 9: 64 lines, oldest dropped */
#define BACKOFF_MIN_MS   1000
#define BACKOFF_MAX_MS   30000
#define KEEPALIVE_S      10       /* notice a dead link in ~15 s, not the default 2 min */
#define CONNECT_GUARD_MS 30000    /* re-arm if an attempt never reports back */
#define IDLE_WAKE_MS     500      /* how often to check the retry time */

static bool s_wifi_up;          /* associated and holding an IP */
static bool s_net_ready;        /* the WiFi DRIVER came up (ESP-NOW can work) */
static bool s_tried;            /* bring-up has been attempted */
static int  s_retries;

/* MQTT state. s_client and s_task are set once in mqtt_link_start() and never
 * change. The flags below are written by the esp-mqtt task or the WiFi event
 * task and read by ours; each is a single word, so no lock is needed. */
static esp_mqtt_client_handle_t s_client;
static TaskHandle_t             s_task;
static volatile bool            s_mqtt_up;
static volatile bool            s_started;    /* esp_mqtt_client_start() done */
static volatile TickType_t      s_retry_at;   /* next connect attempt */
static volatile uint32_t        s_backoff_ms = BACKOFF_MIN_MS;
static char s_topic_tx[64];
static char s_topic_cmd[64];

bool mqtt_link_wifi_up(void)   { return s_wifi_up; }
bool mqtt_link_mqtt_up(void)   { return s_mqtt_up; }
bool mqtt_link_net_ready(void) { return s_net_ready; }
bool mqtt_link_wifi_set(void)  { return CONFIG_GLOSA_WIFI_SSID[0] != '\0'; }

/* ------------------------------------------------------------- outbox     */

/*
 * A ring of 64 fixed slots, oldest first. Lines over PROTO_LINE_MAX are only
 * ever `rt`, a bench diagnostic sent on request; those stay serial-only.
 *
 * The lock is a spinlock (critical section), not a mutex: it is held only for
 * one memcpy of at most 256 bytes, never across a network call, so the
 * publisher can never be made to wait on the network. 64 x 258 bytes is about
 * 16.5 KB of static RAM.
 */
typedef struct {
    uint16_t len;
    char     data[PROTO_LINE_MAX];
} outbox_slot_t;

static outbox_slot_t s_outbox[OUTBOX_SLOTS];
static unsigned      s_head;       /* index of the oldest line */
static unsigned      s_count;
static uint32_t      s_dropped;    /* lines pushed out by newer ones */
static portMUX_TYPE  s_outbox_lock = portMUX_INITIALIZER_UNLOCKED;

/* Copy the oldest line out. Returns false when the outbox is empty. */
static bool outbox_take(char *out, size_t *len)
{
    bool got = false;

    taskENTER_CRITICAL(&s_outbox_lock);
    if (s_count > 0) {
        const outbox_slot_t *slot = &s_outbox[s_head];
        memcpy(out, slot->data, slot->len);
        *len    = slot->len;
        s_head  = (s_head + 1) % OUTBOX_SLOTS;
        s_count--;
        got = true;
    }
    taskEXIT_CRITICAL(&s_outbox_lock);

    return got;
}

void mqtt_link_publish(const char *json, size_t len)
{
    /* Called for every line comms.c sends, from the comms and heartbeat
     * tasks, so it must stay cheap and must never block. */
    if (s_client == NULL || len == 0 || len > PROTO_LINE_MAX) {
        return;   /* MQTT not configured, or an `rt` line */
    }

    taskENTER_CRITICAL(&s_outbox_lock);
    if (s_count == OUTBOX_SLOTS) {
        /* Full: drop the oldest. Recent telemetry is worth more than stale. */
        s_head = (s_head + 1) % OUTBOX_SLOTS;
        s_count--;
        s_dropped++;
    }
    outbox_slot_t *slot = &s_outbox[(s_head + s_count) % OUTBOX_SLOTS];
    memcpy(slot->data, json, len);
    slot->len = (uint16_t)len;
    s_count++;
    taskEXIT_CRITICAL(&s_outbox_lock);

    xTaskNotifyGive(s_task);
}

/* ------------------------------------------------------------- mqtt       */

/*
 * A message on our cmd topic. It goes through comms_submit_cmd(), exactly as
 * a line typed on serial does, so the ack (or the error ack) comes back on the
 * telemetry topic like any other line.
 *
 * esp-mqtt splits a message bigger than its 1 KB buffer across several DATA
 * events. A command is a few dozen bytes, so a split one is not a command:
 * it is ignored rather than reassembled.
 */
static void on_cmd(const esp_mqtt_event_handle_t e)
{
    if (e->current_data_offset != 0 || e->data_len != e->total_data_len ||
        e->data_len <= 0 || e->data_len >= PROTO_LINE_MAX) {
        return;
    }

    char line[PROTO_LINE_MAX];
    memcpy(line, e->data, (size_t)e->data_len);
    line[e->data_len] = '\0';
    comms_submit_cmd(line, (size_t)e->data_len);
}

/* Events from the esp-mqtt task. Only flags and the backoff change here; the
 * decisions are made in mqtt_task(). */
static void on_mqtt_event(void *arg, esp_event_base_t base,
                          int32_t id, void *data)
{
    (void)arg;
    (void)base;

    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        s_mqtt_up    = true;
        s_backoff_ms = BACKOFF_MIN_MS;
        /* Subscribe on every connect: the broker forgets us when we drop. */
        (void)esp_mqtt_client_subscribe(s_client, s_topic_cmd, 0);
        ESP_LOGI(TAG, "mqtt connected, publishing to %s", s_topic_tx);
        xTaskNotifyGive(s_task);          /* flush what queued up offline */
        break;

    case MQTT_EVENT_DISCONNECTED:
        /* Fires for a dropped link AND for a failed attempt. Either way,
         * wait the current backoff, then double it for next time. */
        if (s_mqtt_up) {
            ESP_LOGW(TAG, "mqtt disconnected");
        }
        s_mqtt_up    = false;
        s_retry_at   = xTaskGetTickCount() + pdMS_TO_TICKS(s_backoff_ms);
        s_backoff_ms = (s_backoff_ms * 2 > BACKOFF_MAX_MS) ? BACKOFF_MAX_MS
                                                           : s_backoff_ms * 2;
        xTaskNotifyGive(s_task);
        break;

    case MQTT_EVENT_DATA:
        on_cmd((esp_mqtt_event_handle_t)data);
        break;

    default:
        break;
    }
}

/* Start or retry the connection, if WiFi is up and the backoff has run out. */
static void try_connect(void)
{
    if (!s_wifi_up) {
        return;                     /* WiFi coming back wakes us */
    }
    if ((int32_t)(xTaskGetTickCount() - s_retry_at) < 0) {
        return;                     /* still backing off */
    }

    /* Until the attempt reports back (connected or disconnected), do not
     * start another one. The guard re-arms us if it never does. */
    s_retry_at = xTaskGetTickCount() + pdMS_TO_TICKS(CONNECT_GUARD_MS);

    if (!s_started) {
        if (esp_mqtt_client_start(s_client) == ESP_OK) {
            s_started = true;
        }
    } else {
        (void)esp_mqtt_client_reconnect(s_client);
    }
}

/*
 * Task: move lines from the outbox to the broker, and own reconnecting.
 *
 * It sleeps until something changes: a new line, a connect or disconnect, or
 * WiFi coming up. The 500 ms timeout is only there to notice that a backoff
 * has run out.
 */
static void mqtt_task(void *arg)
{
    (void)arg;
    char   line[PROTO_LINE_MAX];
    size_t len;

    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(IDLE_WAKE_MS));

        if (!s_mqtt_up) {
            try_connect();
            continue;               /* lines wait in the outbox */
        }

        while (s_mqtt_up && s_wifi_up && outbox_take(line, &len)) {
            /* QoS 0: telemetry is replaced every second, so a resend would
             * only deliver something already out of date. A failure means
             * the link just died; that one line is lost and esp-mqtt will
             * report the disconnect. */
            if (esp_mqtt_client_publish(s_client, s_topic_tx, line,
                                        (int)len, 0, 0) < 0) {
                break;
            }
        }
    }
}

/*
 * Abandon network bring-up on the first failure, without taking the board
 * down with it.
 *
 * Deliberately NOT ESP_ERROR_CHECK(), which panics and reboots. A board that
 * boot-loops because its radio would not start is strictly worse than one
 * that runs the junction with no radio: the lamps are the safety-critical
 * part, the network is a convenience. `return` here leaves this function
 * early with s_net_ready still false, which every caller already handles.
 */
#define NET_TRY(expr)                                                        \
    do {                                                                     \
        const esp_err_t _err = (expr);                                       \
        if (_err != ESP_OK) {                                                \
            ESP_LOGE(TAG, "%s failed (%s) -- running with no network",        \
                     #expr, esp_err_to_name(_err));                          \
            return;                                                          \
        }                                                                    \
    } while (0)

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

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        (void)esp_wifi_connect();
        return;
    }

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_wifi_up = false;
        /* esp-mqtt notices the dead socket by itself (keepalive or a failed
         * write) and reports it; mqtt_task() stops sending as soon as
         * s_wifi_up is false, so lines wait in the outbox meanwhile. */

        /* Log only the first few, then go quiet. An AP that is switched off
         * would otherwise fill the serial link -- which is shared with the
         * protocol -- with one line every couple of seconds for the rest of
         * the demo. */
        if (s_retries < CONFIG_GLOSA_WIFI_MAX_RETRY) {
            /* The reason code says why (201 = AP not found, 15 = wrong
             * password, 8 = AP left), which is the first question asked. */
            const wifi_event_sta_disconnected_t *d = data;
            ESP_LOGW(TAG, "wifi disconnected (reason %u), retrying",
                     (unsigned)d->reason);
        } else if (s_retries == CONFIG_GLOSA_WIFI_MAX_RETRY) {
            ESP_LOGW(TAG, "wifi still down; retrying quietly from here on");
        }
        s_retries++;

        vTaskDelay(pdMS_TO_TICKS(2000));
        (void)esp_wifi_connect();
        return;
    }

    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = (const ip_event_got_ip_t *)data;
        s_wifi_up = true;
        s_retries = 0;
        ESP_LOGI(TAG, "wifi up, ip " IPSTR, IP2STR(&e->ip_info.ip));

        /* WiFi is back: reconnect to the broker now, not after whatever
         * backoff built up while the network was gone. */
        s_backoff_ms = BACKOFF_MIN_MS;
        s_retry_at   = xTaskGetTickCount();
        if (s_task != NULL) {
            xTaskNotifyGive(s_task);
        }
        return;
    }
}

/* ------------------------------------------------------------------ start  */

/*
 * Create the MQTT client and our task. Called once WiFi has been configured;
 * nothing connects until WiFi has an IP. Failure here means "no MQTT", never
 * "no board".
 */
static void mqtt_setup(const char *dev, const task_cfg_t *cfg)
{
    const char *uri = CONFIG_GLOSA_MQTT_URI;
    if (uri[0] == '\0') {
        ESP_LOGI(TAG, "no MQTT broker set; MQTT disabled");
        return;
    }

    snprintf(s_topic_tx, sizeof(s_topic_tx), "cs4447/%s/%s/telemetry",
             CONFIG_GLOSA_TEAM, dev);
    snprintf(s_topic_cmd, sizeof(s_topic_cmd), "cs4447/%s/%s/cmd",
             CONFIG_GLOSA_TEAM, dev);

    const char *user = CONFIG_GLOSA_MQTT_USER;
    const char *pass = CONFIG_GLOSA_MQTT_PASSWORD;
    const esp_mqtt_client_config_t mc = {
        .broker.address.uri               = uri,
        .credentials.username             = user[0] ? user : NULL,
        .credentials.authentication.password = pass[0] ? pass : NULL,
        .session.keepalive                = KEEPALIVE_S,
        .network.disable_auto_reconnect   = true,   /* our backoff instead */
        .task.priority                    = cfg->prio,
    };

    esp_mqtt_client_handle_t client = esp_mqtt_client_init(&mc);
    if (client == NULL) {
        ESP_LOGE(TAG, "esp_mqtt_client_init failed -- running without MQTT");
        return;
    }
    if (esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID,
                                       on_mqtt_event, NULL) != ESP_OK) {
        ESP_LOGE(TAG, "could not register MQTT events -- running without MQTT");
        esp_mqtt_client_destroy(client);
        return;
    }

    if (xTaskCreatePinnedToCore(mqtt_task, "mqtt", cfg->stack, NULL,
                                cfg->prio, &s_task, cfg->core) != pdPASS) {
        ESP_LOGE(TAG, "could not create the mqtt task -- running without MQTT");
        esp_mqtt_client_destroy(client);
        return;
    }

    /* Last, because mqtt_link_publish() treats a non-NULL client as "MQTT is
     * on" and notifies s_task. */
    s_client = client;
}

void mqtt_link_start(QueueHandle_t cmd_q, const char *dev,
                     const task_cfg_t *cfg)
{
    (void)cmd_q;   /* MQTT commands reach it through comms_submit_cmd() */

    if (s_tried) {
        return;
    }
    s_tried = true;

    /* NVS: the WiFi driver keeps calibration data here. A fresh or
     * repartitioned flash comes back NO_FREE_PAGES, which is recoverable by
     * erasing -- worth handling, because it otherwise blocks the first boot
     * after a partition change. */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        if (nvs_flash_erase() == ESP_OK) {
            err = nvs_flash_init();
        }
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_flash_init failed (%s) -- running with no network",
                 esp_err_to_name(err));
        return;
    }

    NET_TRY(esp_netif_init());

    /* INVALID_STATE just means somebody already created the default loop,
     * which is success as far as we are concerned. */
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_event_loop_create_default failed (%s) -- no network",
                 esp_err_to_name(err));
        return;
    }

    const char *ssid = CONFIG_GLOSA_WIFI_SSID;
    const bool  have_creds = (ssid[0] != '\0');

    /*
     * The TCP/IP netif is created ONLY when there are credentials to use it.
     * ESP-NOW works at the WiFi driver level, below lwIP, so connected mode
     * needs no netif at all. Skipping it offline saves the RAM, and it also
     * removes a failure path we could not make non-fatal if we wanted to:
     * esp_netif_create_default_wifi_sta() has an assert() on allocation
     * inside the IDF.
     */
    if (have_creds && esp_netif_create_default_wifi_sta() == NULL) {
        ESP_LOGE(TAG, "could not create the wifi netif -- running with no network");
        return;
    }

    const wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    NET_TRY(esp_wifi_init(&init));

    /* Keep the config in RAM. Writing the SSID to flash on every boot is
     * pointless here and it is one less place a credential can persist. */
    NET_TRY(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    NET_TRY(esp_wifi_set_mode(WIFI_MODE_STA));

    if (have_creds) {
        NET_TRY(esp_event_handler_instance_register(
            WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL, NULL));
        NET_TRY(esp_event_handler_instance_register(
            IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi_event, NULL, NULL));

        wifi_config_t wc = { 0 };
        strncpy((char *)wc.sta.ssid, ssid, sizeof(wc.sta.ssid) - 1);
        strncpy((char *)wc.sta.password, CONFIG_GLOSA_WIFI_PASSWORD,
                sizeof(wc.sta.password) - 1);
        NET_TRY(esp_wifi_set_config(WIFI_IF_STA, &wc));
    }

    NET_TRY(esp_wifi_start());

    /* The driver is up. ESP-NOW can now initialise even if we never associate
     * with an access point. */
    s_net_ready = true;

    if (!have_creds) {
        /*
         * No credentials: say so ONCE, in words that tell whoever flashed the
         * board how to fix it, and carry on. Nothing else on the board is
         * affected -- this is spec requirement 6, that control keeps working
         * whether or not the host or network is there. No SSID is committed
         * on purpose: a board that searched for an absent hotspot would hop
         * channels and break ESP-NOW, so "not set up" must mean "offline".
         *
         * We still pin the channel, because ESP-NOW only reaches peers on the
         * SAME channel. With no AP to follow, both boards sit on
         * CONFIG_GLOSA_ESPNOW_CHANNEL and connected mode works with no
         * infrastructure at all -- which is how it will be demonstrated. Once
         * WiFi credentials ARE set the channel is the AP's instead, so BOTH
         * boards must join the same AP or ESP-NOW will go quiet. That trap is
         * documented in the README.
         *
         * A failure here is only a warning: ESP-NOW may still work if both
         * boards happen to be on the same default channel.
         */
        ESP_LOGW(TAG, "WiFi not set up: run idf.py menuconfig, open "
                      "CS4447 traffic-glosa > WiFi, set the SSID and password. "
                      "Running offline; lights and ESP-NOW are unaffected.");

        err = esp_wifi_set_channel(CONFIG_GLOSA_ESPNOW_CHANNEL,
                                   WIFI_SECOND_CHAN_NONE);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "could not pin channel %d (%s); ESP-NOW may not reach "
                          "the other board", CONFIG_GLOSA_ESPNOW_CHANNEL,
                     esp_err_to_name(err));
        }
    } else {
        ESP_LOGI(TAG, "wifi starting, ssid set via menuconfig");
        mqtt_setup(dev, cfg);
    }
}
