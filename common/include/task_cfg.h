/*
 * task_cfg.h -- how a shared module is told what priority, core and stack to
 * run at.
 *
 * The `common` component deliberately contains no priority, core or stack
 * number of its own. Those belong to each board's config.h (see CLAUDE.md),
 * so main.c reads them from there and passes them down. That keeps the whole
 * real-time design readable on one page per board instead of being split
 * between a board and a shared library.
 */
#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

typedef struct {
    UBaseType_t prio;    /* FreeRTOS priority: higher number = higher prio */
    BaseType_t  core;    /* 0 = comms/WiFi core, 1 = real-time core        */
    uint32_t    stack;   /* bytes */
} task_cfg_t;
