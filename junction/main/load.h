/*
 * load.h -- the deliberate CPU hog, priority 1 on core 1.
 *
 * This is the project's proof that the priority design actually works
 * (spec requirement 7, "control deadlines are still met when a low-priority
 * task is deliberately overloaded"). It is pinned to core 1, the SAME core as
 * the control loop, on purpose: parking it on the idle core would prove
 * nothing at all.
 *
 * With `load on` the hog spins flat out at priority 1. The control task at
 * priority 10 preempts it on every tick, so the `stats` message should show
 * no change in period min/avg/max and no deadline misses -- while the idle
 * task is starved and CPU use on core 1 goes to 100%.
 */
#pragma once

#include <stdbool.h>

#include "task_cfg.h"

void load_start(const task_cfg_t *cfg);

/* Switch the hog on or off. Called from the control task; sets a flag only. */
void load_set(bool on);
