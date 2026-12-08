/*
 * load.c -- see load.h. Priority 1, core 1.
 */

#include "load.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"

static const char *TAG = "load";

static volatile bool s_on;

void load_set(bool on)
{
    s_on = on;
}

/*
 * Priority CFG_PRIO_LOAD (1), core CFG_CORE_REALTIME (1).
 *
 * When off, it sleeps in 100 ms steps so it costs nothing. When on, it spins
 * on integer work with no delay at all. The `volatile` accumulator stops the
 * compiler from noticing the result is unused and optimising the loop away --
 * which it will, at -O2, if you let it.
 */
static void load_task(void *arg)
{
    (void)arg;
    volatile uint32_t sink = 0;

    for (;;) {
        if (!s_on) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        /* A bounded burst, then round the loop again to re-read the flag, so
         * `load off` takes effect immediately rather than at the end of some
         * long computation. There is no vTaskDelay() in this path: starving
         * the idle task is the entire point. */
        for (int i = 0; i < 100000; i++) {
            sink = sink * 1664525u + 1013904223u;
        }
    }
}

void load_start(const task_cfg_t *cfg)
{
    xTaskCreatePinnedToCore(load_task, "load", cfg->stack, NULL,
                            cfg->prio, NULL, cfg->core);
    ESP_LOGI(TAG, "load hog ready (off), prio %u core %d",
             (unsigned)cfg->prio, (int)cfg->core);
}
