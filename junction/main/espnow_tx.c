/*
 * espnow_tx.c -- broadcast the junction's phase at 5 Hz. Priority 4, core 0.
 *
 * THE HANDOFF, which is the part worth explaining in the interview:
 *
 * The producer of this data is the control task -- priority 10 on core 1,
 * with a 10 ms deadline. The consumer is this task, priority 4 on core 0.
 * So the handoff has to be one the producer can never be made to wait on.
 *
 * A mutex would be exactly the wrong choice: this task could hold it while
 * being preempted, and the control task would then block on a priority-4
 * task. That is textbook priority inversion, and FreeRTOS priority
 * inheritance would only bound it, not remove it.
 *
 * Instead this is a one-deep MAILBOX: xQueueOverwrite() from the control task
 * and xQueuePeek() here. Overwrite on a length-1 queue never blocks and never
 * fails -- it replaces whatever was there, which is precisely the semantics
 * we want, because a phase packet that was superseded 10 ms ago is of no
 * interest to anyone. Peek does not consume, so if the control task ever
 * stopped we would keep sending the last known phase rather than nothing.
 *
 * Compare car/espnow_rx.c, which uses a mutex for the mirror-image job: there
 * the writer is a driver callback and the reader is the predictor, neither of
 * which has a hard deadline, so a mutex is the simpler and better fit. The
 * choice follows from who is allowed to wait, not from taste.
 */

#include "espnow_tx.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_now.h"
#include "esp_wifi.h"

#include "config.h"
#include "mqtt_link.h"

static const char *TAG = "espnow_tx";

/* ESP-NOW broadcast address. A broadcast rather than a paired unicast is
 * deliberate: any car that drives up should be able to hear the junction
 * without the junction having been told its MAC address first, which is the
 * only way the idea scales past our two boards. */
static const uint8_t BROADCAST_MAC[ESP_NOW_ETH_ALEN] =
    { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

/* What the control task hands over. The wire struct plus the one flag that
 * decides whether to transmit, kept separate so espnow_phase_t stays exactly
 * the bytes that go on the air. */
typedef struct {
    espnow_phase_t phase;
    bool           enabled;
} mbox_t;

static QueueHandle_t s_mbox;        /* length 1: a latest-value mailbox */
static uint32_t      s_seq;
static uint32_t      s_sent;
static uint32_t      s_failed;
static bool          s_ready;

void espnow_tx_counts(uint32_t *sent, uint32_t *failed)
{
    if (sent)   { *sent   = s_sent; }
    if (failed) { *failed = s_failed; }
}

void espnow_tx_publish(const espnow_phase_t *phase, bool enabled)
{
    if (s_mbox == NULL) {
        return;
    }

    const mbox_t m = { .phase = *phase, .enabled = enabled };

    /* Never blocks, never fails, never needs a return check: on a length-1
     * queue this replaces the contents whether or not anything was there. */
    xQueueOverwrite(s_mbox, &m);
}

/* ------------------------------------------------------------- send callback */

/*
 * Runs on the WiFi task. Counts only -- no logging, because at 5 Hz a failing
 * link would otherwise flood the serial port that the protocol shares.
 */
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
static void on_sent(const esp_now_send_info_t *info, esp_now_send_status_t status)
#else
/* IDF before 5.5 passes the peer MAC instead of a send-info struct. We use
 * neither, so this only keeps the file building on an older IDF install. */
static void on_sent(const uint8_t *info, esp_now_send_status_t status)
#endif
{
    (void)info;
    if (status == ESP_NOW_SEND_SUCCESS) {
        s_sent++;
    } else {
        s_failed++;
    }
}

/* ---------------------------------------------------------------- the task */

static void espnow_tx_task(void *arg)
{
    (void)arg;

    TickType_t last_wake = xTaskGetTickCount();
    bool       announced_off = false;

    for (;;) {
        xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(CFG_ESPNOW_PERIOD_MS));

        mbox_t m;
        if (xQueuePeek(s_mbox, &m, 0) != pdTRUE) {
            continue;        /* the control task has not published yet */
        }

        if (!m.enabled) {
            /* `broadcast off`. Say it once so the demo step is visible in the
             * log, then go quiet: this is the moment the car is supposed to
             * fall back to its learned model. */
            if (!announced_off) {
                announced_off = true;
                ESP_LOGI(TAG, "broadcast OFF -- the car should fall back to "
                              "its learned model within 1 s");
            }
            continue;
        }
        if (announced_off) {
            announced_off = false;
            ESP_LOGI(TAG, "broadcast ON");
        }

        /* seq is stamped here, at transmission, so it counts packets actually
         * put on the air rather than control ticks. */
        m.phase.seq = ++s_seq;

        const esp_err_t err = esp_now_send(BROADCAST_MAC,
                                           (const uint8_t *)&m.phase,
                                           sizeof(m.phase));
        if (err != ESP_OK) {
            s_failed++;
        }
    }
}

/* ------------------------------------------------------------------ start  */

/*
 * Nothing here is fatal. Connected mode is the "nice to have" half of the
 * project; if the radio will not start, the junction runs without it and the
 * car falls back to the learned model -- which is exactly the behaviour the
 * `broadcast off` demo step shows deliberately. A board that refused to
 * control its lamps because ESP-NOW failed would be a far worse outcome than
 * one that quietly drops back to unconnected operation.
 *
 * On any failure: log once, create no task, and leave s_mbox NULL so that
 * espnow_tx_publish() from the control task is a no-op.
 */
void espnow_tx_start(const task_cfg_t *cfg)
{
    /* No WiFi driver means no ESP-NOW. Checked rather than attempted, so the
     * log says what is actually wrong instead of reporting a confusing
     * esp_now_init() error. */
    if (!mqtt_link_net_ready()) {
        ESP_LOGW(TAG, "wifi driver not up -- no broadcast; the car will use "
                      "its learned model");
        return;
    }

    s_mbox = xQueueCreate(1, sizeof(mbox_t));
    if (s_mbox == NULL) {
        ESP_LOGE(TAG, "out of memory for the phase mailbox -- no broadcast");
        return;
    }

    esp_err_t err = esp_now_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_now_init failed (%s) -- no broadcast",
                 esp_err_to_name(err));
        return;
    }
    (void)esp_now_register_send_cb(on_sent);   /* counters only; not critical */

    /* channel 0 = "whatever channel the station is on". That keeps this
     * correct both offline (where mqtt_link pinned the channel) and
     * associated (where the AP chose it). */
    const esp_now_peer_info_t peer = {
        .channel = 0,
        .ifidx   = WIFI_IF_STA,
        .encrypt = false,
        .peer_addr = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff },
    };
    err = esp_now_add_peer(&peer);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_now_add_peer failed (%s) -- no broadcast",
                 esp_err_to_name(err));
        return;
    }

    uint8_t ch = 0;
    wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE;
    (void)esp_wifi_get_channel(&ch, &second);

    if (xTaskCreatePinnedToCore(espnow_tx_task, "espnow_tx", cfg->stack, NULL,
                                cfg->prio, NULL, cfg->core) != pdPASS) {
        ESP_LOGE(TAG, "could not create the broadcast task -- no broadcast");
        return;
    }

    s_ready = true;
    ESP_LOGI(TAG, "broadcasting phase at %u Hz on channel %u, prio %u core %d",
             (unsigned)(1000u / CFG_ESPNOW_PERIOD_MS), (unsigned)ch,
             (unsigned)cfg->prio, (int)cfg->core);
}
