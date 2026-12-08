/*
 * predict.h -- the task that owns the learning model.
 *
 * The model itself (predict_model.h) is pure logic and is touched by this
 * task and nothing else. Everything another task needs goes through the two
 * functions below.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "protocol.h"
#include "task_cfg.h"

void predict_start(QueueHandle_t event_q, QueueHandle_t cmd_q,
                   QueueHandle_t status_q, const task_cfg_t *cfg);

/*
 * The latest prediction, for the indicator to poll. Any pointer may be NULL.
 * Returns false if the car is stopped or the value could not be read, in
 * which case the indicator shows nothing rather than a stale countdown.
 */
bool predict_get(light_t *light, int32_t *eta_ms, uint8_t *conf_pct);

/* Clear the learned model. Called from the reset button's task; sets a flag
 * that the predict task acts on, so the model stays single-owner. */
void predict_reset_model(void);
