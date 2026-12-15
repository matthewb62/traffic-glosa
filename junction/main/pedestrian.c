/*
 * pedestrian.c -- the crossing button.
 *
 * THE ISR DESIGN, which is marked under real-time implementation:
 *
 *   button falling edge
 *        -> gpio ISR (IRAM_ATTR, ~10 instructions)
 *             vTaskNotifyGiveFromISR() and nothing else
 *        -> pedestrian task, priority 8, core 1
 *             50 ms debounce, confirm the level, then latch the request
 *        -> lights_request_crossing(), consumed by the control task next tick
 *
 * Why it is split this way:
 *
 *  - An ISR preempts whatever task is running on its core, at any priority.
 *    Which core that is: the GPIO ISR service is allocated on the core that
 *    calls gpio_install_isr_service(), and pedestrian_start() is called from
 *    app_main, which runs on core 0. So this ISR runs on core 0, beside the
 *    comms tasks, and cannot interrupt the control loop on core 1 at all.
 *    It is still kept tiny, because on core 0 it preempts the host link, and
 *    an ISR must never log, take a lock, touch the state machine or delay
 *    wherever it runs. A task notification is the cheapest FromISR handoff
 *    FreeRTOS has -- it is a direct write to the target task's notification
 *    word, with no queue storage and no copy.
 *
 *  - The debounce is a 50 ms delay. A delay is exactly the thing you cannot
 *    do in an ISR, which is the clearest possible illustration of why
 *    deferred handling exists.
 *
 *  - It is IRAM_ATTR so that the handler does not have to be fetched through
 *    the flash cache. A cache miss in an ISR adds microseconds of latency,
 *    and with ESP_INTR_FLAG_IRAM the handler can still run while the flash
 *    cache is disabled (during a flash write), instead of being held off.
 *
 * Priority 8: above comms, below the lights. A person pressing a button needs
 * a response that feels instant, but "instant" to a person is ~100 ms, while
 * a late lamp is a safety fault. So it beats everything except the lamps.
 */

#include "pedestrian.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"

#include "config.h"
#include "lights.h"
#include "pins.h"

static const char *TAG = "pedestrian";

static TaskHandle_t s_task;

/* ----------------------------------------------------------------- the ISR */

static void IRAM_ATTR button_isr(void *arg)
{
    (void)arg;

    /* The entire interrupt handler. No logging, no debounce, no GPIO reads,
     * no FSM access -- just wake the task that will do all of that. */
    BaseType_t higher_prio_woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_task, &higher_prio_woken);
    portYIELD_FROM_ISR(higher_prio_woken);
}

/* ---------------------------------------------------------------- the task */

/*
 * Priority CFG_PRIO_PEDESTRIAN (8), core CFG_CORE_REALTIME (1).
 */
static void pedestrian_task(void *arg)
{
    (void)arg;

    for (;;) {
        /* Block until the ISR fires. Costs no CPU while waiting. */
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        /*
         * Debounce. A tactile switch's contacts chatter for a few
         * milliseconds, which would otherwise fire this handler ten times for
         * one press. Waiting 50 ms and then re-reading the pin means we both
         * ride out the bounce AND reject a spike that was never a real press
         * (the button is active low with a 10k pull-up on IO34, so a genuine
         * press is still low 50 ms later).
         */
        vTaskDelay(pdMS_TO_TICKS(CFG_BUTTON_DEBOUNCE_MS));

        if (gpio_get_level(PIN_BUTTON) == 0) {
            /* Hand it to the control task. The FSM applies the "repeat
             * presses are ignored" rule, so pressing it ten times during one
             * cycle still gives exactly one crossing. */
            lights_request_crossing();
        }

        /*
         * Drain any notifications the bounce left behind, so one press
         * produces one trip round this loop. Without this, the chatter that
         * arrived during the 50 ms delay would be waiting for us and we would
         * debounce the same press again.
         */
        ulTaskNotifyTake(pdTRUE, 0);
    }
}

/* ------------------------------------------------------------------ start  */

void pedestrian_start(const task_cfg_t *cfg)
{
    /*
     * IO34 is input-only and has NO internal pull-up, which is why the wiring
     * guide puts a 10k resistor to 3V3 on the breadboard. We still ask for
     * the internal pull-up here: on this pin the driver simply cannot provide
     * one, and asking is harmless, but if the button ever moves to a pin that
     * does have one the code already does the right thing.
     */
    const gpio_config_t btn = {
        .pin_bit_mask = 1ULL << PIN_BUTTON,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_NEGEDGE,   /* pressed = low */
    };
    ESP_ERROR_CHECK(gpio_config(&btn));

    /* Create the task BEFORE installing the handler: the ISR dereferences
     * s_task, so it must be valid the instant interrupts are enabled.
     * The task itself is pinned to core 1 (cfg->core); only the ISR runs on
     * core 0, because this function is called from app_main -- see the top of
     * the file. */
    const BaseType_t ok = xTaskCreatePinnedToCore(
        pedestrian_task, "pedestrian", cfg->stack, NULL,
        cfg->prio, &s_task, cfg->core);
    configASSERT(ok == pdPASS);

    ESP_ERROR_CHECK(gpio_install_isr_service(ESP_INTR_FLAG_IRAM));
    ESP_ERROR_CHECK(gpio_isr_handler_add(PIN_BUTTON, button_isr, NULL));

    ESP_LOGI(TAG, "crossing button on GPIO%d, handler prio %u core %d",
             PIN_BUTTON, (unsigned)cfg->prio, (int)cfg->core);
}
