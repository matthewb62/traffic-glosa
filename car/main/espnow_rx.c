/*
 * espnow_rx.c -- receive the junction's phase broadcast.
 *
 * No task. ESP-NOW hands packets to a callback running on the WiFi task
 * (core 0), and the callback does the least it possibly can: validate the
 * length and version, copy 27 bytes into one slot, stamp the time. The
 * predictor picks it up on its own schedule.
 *
 * That is the same discipline as an ISR, for the same reason: a driver
 * callback runs on somebody else's task, and anything slow in there is time
 * stolen from the WiFi stack.
 *
 * WHY A MUTEX HERE, when the junction's side of this uses a lock-free
 * mailbox: on the junction the writer is the hard real-time control task,
 * which must never be made to wait, so a mutex is unacceptable there. Here
 * neither party has a deadline -- the writer is a network callback and the
 * reader is the predictor at priority 6 -- so a mutex is the simpler, more
 * obvious choice and costs nothing. The critical section is a 27-byte copy.
 */

#include "espnow_rx.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_log.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"

static const char *TAG = "espnow_rx";

static SemaphoreHandle_t s_lock;

static espnow_phase_t s_latest;
static int64_t        s_latest_us;
static bool           s_have;

static uint32_t s_received;
static uint32_t s_rejected;

void espnow_rx_counts(uint32_t *received, uint32_t *rejected)
{
    if (received) { *received = s_received; }
    if (rejected) { *rejected = s_rejected; }
}

/* ------------------------------------------------------- receive callback  */

static void on_recv(const esp_now_recv_info_t *info,
                    const uint8_t *data, int len)
{
    (void)info;

    /*
     * Validate before copying. This is a binary struct arriving over a radio
     * from a separately flashed board, so it is the one place in the project
     * where we genuinely cannot trust the input:
     *
     *  - wrong length: not our packet at all, or a truncated one. Dropping it
     *    is the only safe answer; reading 27 bytes out of a shorter buffer
     *    would be a straightforward overrun.
     *  - wrong version: a junction running older or newer firmware than this
     *    car. Misreading those fields would put a confidently wrong countdown
     *    in front of a driver, which is worse than showing nothing. This is
     *    exactly what the version byte is for.
     */
    if (data == NULL || len != (int)sizeof(espnow_phase_t)) {
        s_rejected++;
        return;
    }

    espnow_phase_t pkt;
    memcpy(&pkt, data, sizeof(pkt));

    if (pkt.version != ESPNOW_PHASE_VERSION) {
        s_rejected++;
        return;
    }

    /* Timestamp taken here, not when the predictor reads it, so the freshness
     * check measures the age of the DATA rather than of the read. */
    const int64_t now_us = esp_timer_get_time();

    if (xSemaphoreTake(s_lock, 0) != pdTRUE) {
        /* The predictor holds the lock for a 27-byte copy, so this is close
         * to impossible -- and if it does happen, the right answer is to drop
         * one packet rather than make the WiFi task wait. Another arrives in
         * 200 ms. */
        s_rejected++;
        return;
    }
    s_latest    = pkt;
    s_latest_us = now_us;
    s_have      = true;
    s_received++;
    xSemaphoreGive(s_lock);
}

/* --------------------------------------------------------------- readout   */

bool espnow_rx_get(espnow_phase_t *out, uint32_t *age_ms)
{
    if (s_lock == NULL) {
        return false;
    }
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(5)) != pdTRUE) {
        return false;
    }

    const bool have = s_have;
    if (have) {
        if (out) {
            *out = s_latest;
        }
        if (age_ms) {
            const int64_t age_us = esp_timer_get_time() - s_latest_us;
            *age_ms = (age_us < 0) ? 0u : (uint32_t)(age_us / 1000);
        }
    }
    xSemaphoreGive(s_lock);
    return have;
}

/* ------------------------------------------------------------------ start  */

void espnow_rx_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    configASSERT(s_lock != NULL);

    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_register_recv_cb(on_recv));

    /*
     * A receiver does not strictly need a peer entry to hear broadcasts, but
     * adding the broadcast address keeps the driver's filtering predictable
     * across IDF versions and costs one table slot.
     */
    const esp_now_peer_info_t peer = {
        .channel = 0,               /* whatever channel the station is on */
        .ifidx   = WIFI_IF_STA,
        .encrypt = false,
        .peer_addr = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff },
    };
    ESP_ERROR_CHECK(esp_now_add_peer(&peer));

    uint8_t ch = 0;
    wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE;
    (void)esp_wifi_get_channel(&ch, &second);

    ESP_LOGI(TAG, "listening for junction broadcasts on channel %u",
             (unsigned)ch);
}
