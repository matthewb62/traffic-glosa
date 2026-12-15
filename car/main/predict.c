/*
 * predict.c -- wraps the pure model in a task: priority 6, core 1.
 *
 * It owns three things:
 *   - the model, which no other task may touch
 *   - the `pred` message, sent every 200 ms
 *   - the car's command handling (start, stop, reset_model, stats, rt)
 *
 * Why priority 6: it must keep up with the sensor task at 10, but the sensor
 * must never wait for it -- hence a queue between them and a lower priority
 * here. It is still well above the comms and reporting tasks, because a
 * prediction that arrives late is a countdown that is wrong.
 *
 * Why it may block and the sensor may not: this task has no deadline of its
 * own. It is woken by work arriving, and if nothing arrives it should use no
 * CPU at all. So it blocks on event_q with a timeout, which doubles as the
 * 200 ms `pred` cadence.
 */

#include "predict.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_timer.h"

#include "config.h"
#include "espnow_rx.h"
#include "predict_model.h"
#include "rtstats.h"
#include "sensor.h"
#include "timing.h"

static const char *TAG = "predict";

static QueueHandle_t s_event_q;
static QueueHandle_t s_cmd_q;
static QueueHandle_t s_status_q;

static bool s_running = true;      /* `stop` silences the indicator */

/* Set from the reset button's task; consumed here so that the model is only
 * ever touched by this task. One flag is all the synchronisation needed. */
static volatile bool s_reset_requested;

/*
 * The latest answer, published for indicator.c to poll.
 *
 * A mutex is acceptable here because neither side has a hard deadline.
 * The writer CAN be made to wait: if the indicator (priority 5) is inside
 * predict_get() when this task (priority 6) wants the lock, this task blocks.
 * That is priority inversion, and two things bound it:
 *   - a FreeRTOS mutex has priority inheritance, so the indicator is raised
 *     to priority 6 while it holds the lock and cannot be preempted by
 *     anything in between; it holds it only for a three-field copy;
 *   - both sides take it with a 10 ms timeout, so the worst case is one
 *     skipped update, never a stall.
 * The junction makes the opposite choice for the same kind of hand-over
 * (espnow_tx.c uses a one-deep mailbox queue): there the writer is the
 * priority-10 control task, which must never wait on anything at all.
 */
static SemaphoreHandle_t s_latest_mutex;
static model_out_t       s_latest;

void predict_reset_model(void)
{
    s_reset_requested = true;
}

bool predict_get(light_t *light, int32_t *eta_ms, uint8_t *conf_pct)
{
    if (s_latest_mutex == NULL) {
        return false;
    }
    if (xSemaphoreTake(s_latest_mutex, pdMS_TO_TICKS(10)) != pdTRUE) {
        return false;
    }

    if (light)    { *light    = s_latest.light; }
    if (eta_ms)   { *eta_ms   = s_latest.eta_green_ms; }
    if (conf_pct) { *conf_pct = s_latest.conf_pct; }

    const bool running = s_running;
    xSemaphoreGive(s_latest_mutex);
    return running;
}

/* ----------------------------------------------------------------- status  */

/*
 * Connected mode. If the junction broadcast a phase in the last
 * CFG_BROADCAST_FRESH_MS (1 s), prefer it over the learned estimate and say
 * so in `src`.
 *
 * What the broadcast replaces, and what it does NOT:
 *
 *  - eta_green_ms comes from the junction, which knows exactly when it will
 *    go green. Nothing we infer can beat that.
 *  - `light` still comes from the SENSORS. The packet reports the colour of
 *    whichever approach is currently served, which is usually not the one
 *    this car is parked on, and we can see our own lamp directly. Using the
 *    thing we can observe over a thing we would have to derive keeps the two
 *    modes honest against each other -- if the badge says `broadcast` and the
 *    colour still matches the lamp, both halves are working.
 *  - confidence becomes 100: the junction is authoritative about its own
 *    timing.
 *
 * Learning continues regardless, which is what makes the fallback instant
 * when the broadcast stops: the model has been kept warm the whole time.
 *
 * Returns true if the broadcast was used.
 */
static bool apply_broadcast(model_out_t *mo)
{
    espnow_phase_t pkt;
    uint32_t       age_ms = 0;

    if (!espnow_rx_get(&pkt, &age_ms)) {
        return false;                  /* never heard from the junction */
    }
    if (age_ms > CFG_BROADCAST_FRESH_MS) {
        return false;                  /* stale: fall back to the model */
    }

    const int32_t eta = pkt.green_in_ms[CFG_WATCHED_APPROACH];

    /* -1 means the junction is stopped, or this approach is not in the
     * rotation at all. Pass the "don't know" straight through rather than
     * silently reverting to a learned guess the junction has just contradicted. */
    mo->eta_green_ms = eta;
    mo->conf_pct     = 100;
    return true;
}

static void push_pred(const model_out_t *mo, bool from_broadcast, uint32_t ms)
{
    status_msg_t m = { .type = MSG_PRED, .ms = ms };

    m.pred.watching       = CFG_WATCHED_APPROACH;
    m.pred.light          = mo->light;
    m.pred.eta_green_ms   = mo->eta_green_ms;
    m.pred.conf_pct       = mo->conf_pct;
    m.pred.from_broadcast = from_broadcast;
    /* cycles and cycle_ms always describe the LEARNED model, even while the
     * broadcast is in use, so the dashboard can show the model staying warm
     * and ready to take over. */
    m.pred.cycles         = mo->cycles;
    m.pred.cycle_ms       = mo->cycle_ms;
    sensor_get_raw(m.pred.raw);

    if (xQueueSend(s_status_q, &m, 0) != pdTRUE) {
        timing_note_drop();
    }
}

static void push_ack(uint32_t id, bool ok, const char *err, uint32_t ms)
{
    status_msg_t m = { .type = MSG_ACK, .ms = ms };
    m.ack.id = id;
    m.ack.ok = ok;
    if (!ok && err != NULL) {
        strncpy(m.ack.err, err, sizeof(m.ack.err) - 1);
    }
    if (xQueueSend(s_status_q, &m, 0) != pdTRUE) {
        timing_note_drop();
    }
}

/* --------------------------------------------------------------- commands  */

static void handle_commands(uint32_t ms)
{
    cmd_msg_t cmd;

    while (xQueueReceive(s_cmd_q, &cmd, 0) == pdTRUE) {
        switch (cmd.type) {
        case CMD_START:
            s_running = true;
            push_ack(cmd.id, true, NULL, ms);
            break;

        case CMD_STOP:
            /* Stops the indicator and the countdown, but NOT the sensor task
             * or the learning. The car should keep watching while it is
             * "parked", so that `start` gives an immediate answer rather than
             * three cycles of nothing. */
            s_running = false;
            push_ack(cmd.id, true, NULL, ms);
            break;

        case CMD_RESET_MODEL:
            model_reset();
            push_ack(cmd.id, true, NULL, ms);
            break;

        case CMD_STATS:
            rtstats_request_stats();
            push_ack(cmd.id, true, NULL, ms);
            break;

        case CMD_RT:
            rtstats_request_rt();
            push_ack(cmd.id, true, NULL, ms);
            break;

        default:
            /* Junction-only commands reaching the car. Acked as unknown
             * rather than ignored, so a mis-targeted dashboard control shows
             * up immediately instead of appearing to work. */
            push_ack(cmd.id, false, "unknown", ms);
            break;
        }
    }
}

/* ---------------------------------------------------------------- the task */

static void predict_task(void *arg)
{
    (void)arg;

    model_reset();

    TickType_t next_pred = xTaskGetTickCount();

    for (;;) {
        /*
         * Wait for an edge, but never longer than it takes for the next
         * `pred` to be due. One blocking call serves both jobs, so there is
         * no polling and no second timer.
         */
        TickType_t now  = xTaskGetTickCount();
        TickType_t wait = (next_pred > now) ? (next_pred - now) : 0;

        light_event_t ev;
        if (xQueueReceive(s_event_q, &ev, wait) == pdTRUE) {
            model_on_edge(ev.lamp, ev.on, ev.t_us);

            /* Drain the rest of the burst before doing anything else: edges
             * arrive in pairs (green off, red on) and feeding them all in
             * before querying keeps the published answer self-consistent. */
            while (xQueueReceive(s_event_q, &ev, 0) == pdTRUE) {
                model_on_edge(ev.lamp, ev.on, ev.t_us);
            }
        }

        if (s_reset_requested) {
            s_reset_requested = false;
            model_reset();
        }

        const int64_t  now_us = esp_timer_get_time();
        const uint32_t ms     = (uint32_t)(now_us / 1000);

        handle_commands(ms);

        /* Recompute and publish for the indicator on every pass, so the LEDs
         * track the model as closely as the model knows how. */
        model_out_t mo;
        model_query(now_us, &mo);

        /* Prefer a fresh broadcast; keep learning either way. */
        const bool from_broadcast = apply_broadcast(&mo);

        if (xSemaphoreTake(s_latest_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
            s_latest = mo;
            xSemaphoreGive(s_latest_mutex);
        }

        /* The `pred` message itself is rate-limited to 200 ms, because that
         * is as fast as a dashboard can usefully redraw and the serial link
         * is shared with the log. */
        now = xTaskGetTickCount();
        if ((int32_t)(now - next_pred) >= 0) {
            next_pred = now + pdMS_TO_TICKS(CFG_PRED_PERIOD_MS);
            push_pred(&mo, from_broadcast, ms);
        }
    }
}

void predict_start(QueueHandle_t event_q, QueueHandle_t cmd_q,
                   QueueHandle_t status_q, const task_cfg_t *cfg)
{
    s_event_q  = event_q;
    s_cmd_q    = cmd_q;
    s_status_q = status_q;

    s_latest_mutex = xSemaphoreCreateMutex();
    configASSERT(s_latest_mutex != NULL);

    xTaskCreatePinnedToCore(predict_task, "predict", cfg->stack, NULL,
                            cfg->prio, NULL, cfg->core);

    ESP_LOGI(TAG, "predicting for approach %s, prio %u core %d",
             proto_approach_name(CFG_WATCHED_APPROACH),
             (unsigned)cfg->prio, (int)cfg->core);
}
