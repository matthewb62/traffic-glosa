/*
 * pedestrian.h -- the crossing button: ISR -> task notification -> debounce.
 *
 * This is the board's ISR (spec requirement 2). The interrupt handler does
 * one thing and nothing else; all the work, including the debounce, happens
 * in a task.
 */
#pragma once

#include "task_cfg.h"

void pedestrian_start(const task_cfg_t *cfg);
