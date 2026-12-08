/*
 * buzzer_pattern.c -- when the crossing buzzer beeps.
 *
 * Section 5 of the design: "Buzzer beeps every 500 ms during [pedestrian
 * green]". That is a short beep on each 500 ms boundary rather than a
 * continuous 500 ms tone, which is what a real crossing sounds like and what
 * makes it obvious in the demo video.
 */

#include "buzzer_pattern.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "buzzer.h"
#include "config.h"
#include "pins.h"

/* How much of each CFG_PED_BEEP_MS window the tone is actually on. */
#define BEEP_ON_MS   150u
#define CHIRP_MS     200u

/* Position within the current beep window, in ms. Owned entirely by the
 * control task, so it needs no protection. */
static uint32_t s_phase_ms;
static bool     s_on;

void buzzer_pattern_init(void)
{
    buzzer_init(PIN_BUZZER, CFG_BUZZER_FREQ_HZ,
                CFG_BUZZER_LEDC_TIMER, CFG_BUZZER_LEDC_CHANNEL);
    s_phase_ms = 0;
    s_on       = false;
    buzzer_set(false);
}

void buzzer_pattern_tick(const fsm_out_t *out, uint32_t dt_ms)
{
    if (out->ped != LIGHT_GREEN) {
        /* Reset the phase so that every crossing starts with a beep on its
         * first tick rather than part-way through a window. */
        s_phase_ms = 0;
        if (s_on) {
            s_on = false;
            buzzer_set(false);
        }
        return;
    }

    s_phase_ms += dt_ms;
    if (s_phase_ms >= CFG_PED_BEEP_MS) {
        s_phase_ms -= CFG_PED_BEEP_MS;
    }

    const bool want = (s_phase_ms < BEEP_ON_MS);

    /* Only touch the LEDC registers on a change. Writing the same duty every
     * 10 ms would work, but there is no reason to spend the cycles inside a
     * loop whose execution time we report. */
    if (want != s_on) {
        s_on = want;
        buzzer_set(want);
    }
}

void buzzer_pattern_chirp(void)
{
    buzzer_set(true);
    vTaskDelay(pdMS_TO_TICKS(CHIRP_MS));
    buzzer_set(false);
    s_on = false;
}
