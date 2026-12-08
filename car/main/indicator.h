/*
 * indicator.h -- the driver-facing output: two LEDs and a buzzer.
 *
 * Priority 5, core 1, every 100 ms. This is the part a person actually looks
 * at, and 100 ms is far faster than anyone can perceive, so it sits below
 * both acquisition and prediction: it is always the right task to make wait.
 */
#pragma once

#include "task_cfg.h"

void indicator_start(const task_cfg_t *cfg);
