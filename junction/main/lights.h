/*
 * lights.h -- the junction's hard real-time control task.
 *
 * This is the one task on the board with a deadline that matters: it runs the
 * state machine, drives the 14 lamps, and must not be late. Everything else
 * on the junction exists to feed it or report on it.
 */
#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "task_cfg.h"

/* Create the control task. cmd_q is drained non-blockingly every tick;
 * status_q is written with timeout 0. */
void lights_start(QueueHandle_t cmd_q, QueueHandle_t status_q,
                  const task_cfg_t *cfg);

/*
 * Latch a pedestrian crossing request. Called from the debounced button
 * handler task (never from the ISR).
 *
 * Thread safety: this sets a single flag that the control task consumes at
 * the top of its next tick, rather than calling into the state machine from
 * another task. The state machine is not re-entrant and the control task must
 * never have to take a lock to run, so a one-bit handoff is the whole
 * synchronisation story.
 */
void lights_request_crossing(void);
