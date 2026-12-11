/*
 * comms.h -- the host link: UART0 RX/TX tasks, the 1 s heartbeat, and the
 * fan-out of everything we transmit to the MQTT link as well.
 *
 * Direction of travel (docs/DESIGN.md section 9):
 *   host --serial--> RX task --cmd_q-->    control task   (commands in)
 *   control task   --status_q--> TX task --serial--> host (status out)
 * That pair is the bi-directional queue exchange the spec asks for, and it is
 * the only path between the host and the control tasks.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "protocol.h"
#include "task_cfg.h"

/* Start the RX, TX and heartbeat tasks. `dev` is "junction" or "car" and is
 * stamped into every outgoing message. Must be called after mqtt_link_start()
 * so the heartbeat can report the real link state.
 *
 * All three tasks run at `cfg`, which the board's main.c fills from its own
 * config.h -- this component holds no priority numbers of its own. */
void comms_start(QueueHandle_t cmd_q, QueueHandle_t status_q, const char *dev,
                 const task_cfg_t *cfg);

/* Send one already-formatted JSON line (no newline). Used by the stats task
 * for the `rt` message, which is built as text rather than as a struct.
 * Takes the UART write mutex, so it must not be called from a task that is
 * not allowed to block -- stats runs at priority 2 for exactly this reason. */
void comms_send_line(const char *json, size_t len);

/* Hand over one complete command line (no newline), from serial or MQTT.
 * Parsed and queued on cmd_q, or acked with an error. Never blocks. */
void comms_submit_cmd(const char *line, size_t len);

/* Count of status messages dropped because status_q was full. Producers push
 * with timeout 0, so a stalled host costs telemetry, never a missed deadline. */
uint32_t comms_drops(void);
