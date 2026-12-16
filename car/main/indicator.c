/*
 * indicator.c -- what the driver sees.
 *
 *   red LED    on while stopped at red
 *   green LED  blinks, faster as the predicted green approaches; solid green
 *   buzzer     short beeps in the last CFG_COUNTDOWN_BEEP_MS before green
 *
 * The blink rate is the whole user interface: it is how a driver reads "how
 * long" without looking at a number. It interpolates linearly between
 * CFG_BLINK_SLOW_MS at CFG_BLINK_HORIZON_MS away and CFG_BLINK_FAST_MS at
 * zero, so the change is continuous rather than stepping between modes.
 *
 * Priority 5, core 1. It polls predict_get() rather than being pushed to,
 * because an indicator that misses an update simply draws the same thing for
 * another 100 ms -- there is nothing here worth a queue.
 */

#include "indicator.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "esp_log.h"

#include "buzzer.h"
#include "config.h"
#include "pins.h"
#include "predict.h"
#include "protocol.h"

static const char *TAG = "indicator";

/* How much of each blink period the green LED is lit, and how long each
 * countdown beep lasts. */
#define BLINK_DUTY_PCT  50u
#define BEEP_ON_MS      60u
#define BEEP_PERIOD_MS 500u

/* Light or darken the go-soon LED. The only place that knows it may be
 * active low (see pins.h), so the task below can think in "on/off". */
static void go_soon_set(bool on)
{
#if LED_GO_SOON_ACTIVE_LOW
    gpio_set_level(PIN_LED_GO_SOON, on ? 0 : 1);   /* 0 = sink = lit */
#else
    gpio_set_level(PIN_LED_GO_SOON, on ? 1 : 0);
#endif
}

static void outputs_init(void)
{
    const gpio_config_t waiting = {
        .pin_bit_mask = 1ULL << PIN_LED_WAITING,
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&waiting));
    gpio_set_level(PIN_LED_WAITING, 0);

    /*
     * Set the go-soon latch to "dark" BEFORE making it an output: the latch
     * powers up at 0, which on an active-low LED means lit, so configuring
     * first would flash it on.
     */
    go_soon_set(false);
    const gpio_config_t go_soon = {
        .pin_bit_mask = 1ULL << PIN_LED_GO_SOON,
#if LED_GO_SOON_ACTIVE_LOW
        /* Open-drain: pull to GND or let go, never drive 3.3 V against a pad
         * the 5 V side is holding at ~2.2-3.2 V. No pull-up: the pad is held
         * up through the LED already. */
        .mode         = GPIO_MODE_OUTPUT_OD,
#else
        .mode         = GPIO_MODE_OUTPUT,
#endif
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&go_soon));

    buzzer_init(PIN_BUZZER, CFG_BUZZER_FREQ_HZ,
                CFG_BUZZER_LEDC_TIMER, CFG_BUZZER_LEDC_CHANNEL);
    buzzer_set(false);
}

/* Blink period for a given time-to-green, in ms. */
static uint32_t blink_period_for(int32_t eta_ms)
{
    if (eta_ms < 0) {
        return CFG_BLINK_SLOW_MS;        /* unknown: slow idle blink */
    }
    if (eta_ms >= (int32_t)CFG_BLINK_HORIZON_MS) {
        return CFG_BLINK_SLOW_MS;
    }

    /* Linear interpolation: at eta 0 -> FAST, at the horizon -> SLOW. */
    const uint32_t span = CFG_BLINK_SLOW_MS - CFG_BLINK_FAST_MS;
    return CFG_BLINK_FAST_MS +
           (uint32_t)((uint64_t)eta_ms * span / CFG_BLINK_HORIZON_MS);
}

/* Priority CFG_PRIO_INDICATOR (5), core CFG_CORE_REALTIME (1). */
static void indicator_task(void *arg)
{
    (void)arg;

    TickType_t last_wake  = xTaskGetTickCount();
    uint32_t   blink_ms   = 0;     /* position within the blink period */
    uint32_t   beep_ms    = 0;     /* position within the beep period  */
    bool       buzzing    = false;

    for (;;) {
        xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(CFG_INDICATOR_PERIOD_MS));

        light_t light    = LIGHT_RED;
        int32_t eta      = -1;
        uint8_t conf     = 0;
        const bool live  = predict_get(&light, &eta, &conf);

        if (!live) {
            /* Stopped: everything dark and silent, so a stopped car is
             * visibly stopped rather than showing a frozen countdown. */
            gpio_set_level(PIN_LED_WAITING, 0);
            go_soon_set(false);
            if (buzzing) { buzzing = false; buzzer_set(false); }
            continue;
        }

        /* --- red LED: are we stopped at a red light? ------------------ */
        gpio_set_level(PIN_LED_WAITING, (light == LIGHT_RED) ? 1 : 0);

        /* --- green LED ------------------------------------------------ */
        if (light == LIGHT_GREEN) {
            /* Solid, and reset the blink phase so the next red starts its
             * blink cleanly instead of part-way through. */
            go_soon_set(true);
            blink_ms = 0;
        } else {
            const uint32_t period = blink_period_for(eta);
            blink_ms += CFG_INDICATOR_PERIOD_MS;
            if (blink_ms >= period) {
                blink_ms -= period;
            }
            const bool on = (blink_ms * 100u) < (period * BLINK_DUTY_PCT);

            /* An unknown eta blinks only if we have some confidence;
             * with none at all the green LED stays dark, which is how the
             * driver can tell "still learning" from "nearly green". */
            go_soon_set(eta >= 0 && conf > 0 && on);
        }

        /* --- buzzer: the last few seconds before green ---------------- */
        const bool in_countdown = (light != LIGHT_GREEN) &&
                                  (eta >= 0) &&
                                  (eta <= (int32_t)CFG_COUNTDOWN_BEEP_MS) &&
                                  (conf > 0);

        if (in_countdown) {
            beep_ms += CFG_INDICATOR_PERIOD_MS;
            if (beep_ms >= BEEP_PERIOD_MS) {
                beep_ms -= BEEP_PERIOD_MS;
            }
            const bool want = (beep_ms < BEEP_ON_MS);
            if (want != buzzing) {
                buzzing = want;
                buzzer_set(want);
            }
        } else {
            beep_ms = 0;
            if (buzzing) { buzzing = false; buzzer_set(false); }
        }
    }
}

void indicator_start(const task_cfg_t *cfg)
{
    outputs_init();

    xTaskCreatePinnedToCore(indicator_task, "indicator", cfg->stack, NULL,
                            cfg->prio, NULL, cfg->core);

    ESP_LOGI(TAG, "indicator up, prio %u core %d",
             (unsigned)cfg->prio, (int)cfg->core);
}
