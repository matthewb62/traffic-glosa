/*
 * rtstats.h -- the reporting task, priority 2 on core 0.
 *
 * It is deliberately the lowest-priority task that does real work: everything
 * it does is formatting and reporting, so it must yield to every control,
 * comms and network task. It owns the only two messages that are built from
 * text rather than from control-loop state:
 *   `stats` -- control-loop timing, every 1 s and on request
 *   `rt`    -- per-task CPU % and stack high-water mark, on request
 */
#pragma once

#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "task_cfg.h"

void rtstats_start(QueueHandle_t status_q, const char *dev,
                   const task_cfg_t *cfg);

/* Called from a control task when a `stats` or `rt` command arrives. Sets a
 * flag and returns immediately -- the control task never waits for the report
 * to be produced. */
void rtstats_request_rt(void);
void rtstats_request_stats(void);

/*
 * A board-specific diagnostic, run by the reporting task when asked.
 *
 * This hook exists so that a diagnostic which needs to PRINT can run at
 * priority 2 on core 0 instead of inside a control task. The junction's
 * pin_dump is the case in point: gpio_dump_io_configuration() writes a
 * screenful to stdout, which is exactly what a 10 ms control loop must never
 * do. The control task only sets a flag; the knowledge of which pins to dump
 * stays in the board's own module.
 */
void rtstats_set_diag(void (*fn)(void));
void rtstats_request_diag(void);
