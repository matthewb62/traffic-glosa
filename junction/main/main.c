/*
 * main.c -- junction board entry point.
 *
 * This file exists to make the real-time design readable in one place. It
 * creates the two queues, then starts every task, and every priority, core
 * and stack size is visible here as a value read from config.h. No module
 * creates a task of its own and no module invents a priority, so the whole
 * schedule can be checked against docs/DESIGN.md section 9 by reading one
 * screen of code.
 *
 * Start order matters:
 *   1. queues           -- so nothing can be handed a null handle
 *   2. buzzer           -- before the control task, which drives it on tick 1
 *   3. lights           -- the control loop comes up first and stays up
 *   4. pedestrian       -- installs the ISR, which needs its task to exist
 *   5. load             -- created idle, waiting for `load on`
 *   6. mqtt_link        -- owns WiFi bring-up; ESP-NOW needs the driver up
 *   7. espnow_tx        -- after mqtt_link, for that reason
 *   8. comms            -- after mqtt_link, so the heartbeat can report it
 *   9. rtstats          -- last; it only reports on the others
 */

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "esp_log.h"

#include "buzzer_pattern.h"
#include "comms.h"
#include "config.h"
#include "espnow_tx.h"
#include "lights.h"
#include "load.h"
#include "mqtt_link.h"
#include "pedestrian.h"
#include "protocol.h"
#include "rtstats.h"
#include "task_cfg.h"

static const char *TAG = "junction";

#define DEV_NAME "junction"

void app_main(void)
{
    ESP_LOGI(TAG, "CS4447 traffic-glosa junction starting");

    /*
     * The two queues that carry everything between the host and the control
     * task. Commands in, status out -- the bi-directional exchange of spec
     * requirement 3. Both are created here so that neither module owns the
     * other's queue, and the depths come from config.h.
     */
    QueueHandle_t cmd_q    = xQueueCreate(CFG_Q_LEN_CMD, sizeof(cmd_msg_t));
    QueueHandle_t status_q = xQueueCreate(CFG_Q_LEN_STATUS, sizeof(status_msg_t));
    configASSERT(cmd_q != NULL && status_q != NULL);

    /* --- real-time core (core 1) ------------------------------------- */

    buzzer_pattern_init();

    const task_cfg_t lights_cfg = {
        .prio  = CFG_PRIO_LIGHTS,
        .core  = CFG_CORE_REALTIME,
        .stack = CFG_STACK_LIGHTS,
    };
    lights_start(cmd_q, status_q, &lights_cfg);

    const task_cfg_t ped_cfg = {
        .prio  = CFG_PRIO_PEDESTRIAN,
        .core  = CFG_CORE_REALTIME,
        .stack = CFG_STACK_PEDESTRIAN,
    };
    pedestrian_start(&ped_cfg);

    /* Pinned to core 1 deliberately: the hog has to compete with the control
     * loop for the same core, or it proves nothing. */
    const task_cfg_t load_cfg = {
        .prio  = CFG_PRIO_LOAD,
        .core  = CFG_CORE_REALTIME,
        .stack = CFG_STACK_LOAD,
    };
    load_start(&load_cfg);

    /* --- comms core (core 0) ----------------------------------------- */

    const task_cfg_t mqtt_cfg = {
        .prio  = CFG_PRIO_MQTT,
        .core  = CFG_CORE_COMMS,
        .stack = CFG_STACK_MQTT,
    };
    mqtt_link_start(cmd_q, DEV_NAME, &mqtt_cfg);

    /* Connected mode. Must follow mqtt_link_start(), which brings the WiFi
     * driver up -- ESP-NOW cannot initialise without it. */
    const task_cfg_t espnow_cfg = {
        .prio  = CFG_PRIO_ESPNOW,
        .core  = CFG_CORE_COMMS,
        .stack = CFG_STACK_ESPNOW,
    };
    espnow_tx_start(&espnow_cfg);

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

    ESP_LOGI(TAG, "all tasks created; send {\"t\":\"cmd\",\"id\":1,\"cmd\":\"start\"}");

    /*
     * app_main returns and its task is deleted. Everything the board does
     * from here on happens in the tasks created above, which is what we want:
     * no work is left sitting in a task whose priority nobody chose.
     */
}
