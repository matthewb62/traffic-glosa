/*
 * reset_button.h -- the car's "forget what you learned" button.
 *
 * The car's ISR (spec requirement 2), built the same way as the junction's
 * crossing button: an IRAM handler that only notifies, and a task that does
 * the debounce and the work.
 */
#pragma once

#include "task_cfg.h"

void reset_button_start(const task_cfg_t *cfg);
