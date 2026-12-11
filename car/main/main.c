/*
 * main.c -- car board entry point.
 *
 * Same discipline as the junction: every queue and every task is created
 * here, and every priority, core and stack size is a value read from
 * config.h, so the board's whole schedule is visible on one screen.
 *
 * The data path, which is worth following once:
 *
 *   two LDRs --ADC--> sensor task (prio 10, core 1)
 *                        | event_q: one light_event_t per debounced edge
 *                        v
 *                     predict task (prio 6, core 1) -- owns the model
 *                        |                    ^
 *                        | status_q           | cmd_q
 *                        v                    |
 *                     comms tasks (prio 5, core 0) <--UART0--> host
 *
 *   predict task --predict_get()--> indicator task (prio 5, core 1) --> LEDs
 *
 *   junction --ESP-NOW--> rx callback (WiFi task, core 0) --> predict task
 *   The predictor prefers a broadcast under 1 s old and otherwise uses what
 *   it learned, so unplugging the junction's broadcast is a visible, instant
 *   fallback rather than a failure.
 *
 * event_q is the car's third queue and is one-directional by design: the
 * sensor task must never be made to wait on the predictor, so it pushes with
 * timeout 0 and counts drops.
 */

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "esp_log.h"

#include "comms.h"
#include "config.h"
#include "espnow_rx.h"
#include "indicator.h"
#include "mqtt_link.h"
#include "predict.h"
#include "protocol.h"
#include "reset_button.h"
#include "rtstats.h"
#include "sensor.h"
#include "task_cfg.h"

static const char *TAG = "car";

#define DEV_NAME "car"

void app_main(void)
{
    ESP_LOGI(TAG, "CS4447 traffic-glosa car starting, watching %s",
             proto_approach_name(CFG_WATCHED_APPROACH));

    QueueHandle_t event_q  = xQueueCreate(CFG_Q_LEN_EVENT, sizeof(light_event_t));
    QueueHandle_t cmd_q    = xQueueCreate(CFG_Q_LEN_CMD, sizeof(cmd_msg_t));
    QueueHandle_t status_q = xQueueCreate(CFG_Q_LEN_STATUS, sizeof(status_msg_t));
    configASSERT(event_q != NULL && cmd_q != NULL && status_q != NULL);

    /* --- real-time core (core 1) ------------------------------------- */

    /* Predict before sensor, so that event_q already has a consumer when the
     * first edges start arriving. */
    const task_cfg_t predict_cfg = {
        .prio  = CFG_PRIO_PREDICT,
        .core  = CFG_CORE_REALTIME,
        .stack = CFG_STACK_PREDICT,
    };
    predict_start(event_q, cmd_q, status_q, &predict_cfg);

    const task_cfg_t sensor_cfg = {
        .prio  = CFG_PRIO_SENSOR,
        .core  = CFG_CORE_REALTIME,
        .stack = CFG_STACK_SENSOR,
    };
    sensor_start(event_q, &sensor_cfg);

    const task_cfg_t indicator_cfg = {
        .prio  = CFG_PRIO_INDICATOR,
        .core  = CFG_CORE_REALTIME,
        .stack = CFG_STACK_INDICATOR,
    };
    indicator_start(&indicator_cfg);

    const task_cfg_t reset_cfg = {
        .prio  = CFG_PRIO_INDICATOR,
        .core  = CFG_CORE_REALTIME,
        .stack = CFG_STACK_RESET_BTN,
    };
    reset_button_start(&reset_cfg);

    /* --- comms core (core 0) ----------------------------------------- */

    const task_cfg_t mqtt_cfg = {
        .prio  = CFG_PRIO_MQTT,
        .core  = CFG_CORE_COMMS,
        .stack = CFG_STACK_MQTT,
    };
    mqtt_link_start(cmd_q, DEV_NAME, &mqtt_cfg);

    /* Connected mode. No task: ESP-NOW delivers into a callback on the WiFi
     * task and the predictor polls the result. Must follow
     * mqtt_link_start(), which brings the WiFi driver up. */
    espnow_rx_start();

    const task_cfg_t comms_cfg = {
        .prio  = CFG_PRIO_COMMS,
        .core  = CFG_CORE_COMMS,
        .stack = CFG_STACK_COMMS,
    };
    comms_start(cmd_q, status_q, DEV_NAME, &comms_cfg);

    const task_cfg_t rtstats_cfg = {
        .prio  = CFG_PRIO_RTSTATS,
        .core  = CFG_CORE_COMMS,
        .stack = CFG_STACK_RTSTATS,
    };
    rtstats_start(status_q, DEV_NAME, &rtstats_cfg);

    ESP_LOGI(TAG, "all tasks created; cover and uncover each LDR to check it");
}
