/*
 * sensor.h -- the car's two LDR channels.
 *
 * Priority 10, core 1, 10 ms: the board's real-time data acquisition. See
 * sensor.c for the self-calibrating threshold, which is the part worth
 * reading.
 */
#pragma once

#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "protocol.h"
#include "task_cfg.h"

/* Start sampling. One light_event_t is pushed onto event_q per confirmed
 * edge, with timeout 0 -- this task never blocks. */
void sensor_start(QueueHandle_t event_q, const task_cfg_t *cfg);

/* Latest raw readings, [0] = red sensor, [1] = green sensor. Reported in the
 * `pred` message so the dashboard can show the signal the decision was made
 * from, which is what makes a misaligned tube obvious at a glance. */
void sensor_get_raw(uint16_t out[2]);

/* The current self-calibrated threshold per channel, 0 if a channel has not
 * seen enough contrast to have one yet. */
void sensor_get_thresholds(uint16_t out[2]);
