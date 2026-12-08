/*
 * buzzer_pattern.h -- the junction's crossing beeper.
 *
 * The LEDC primitive is in common/buzzer.c; this is the pattern layer that
 * decides WHEN to beep. It is driven from the control task rather than from a
 * task of its own, because the beep is a function of the state machine's
 * current phase: deriving it anywhere else would mean two places that have to
 * agree about when the crossing is running.
 */
#pragma once

#include <stdint.h>

#include "lights_fsm.h"

void buzzer_pattern_init(void);

/*
 * Called once per control tick with the FSM's current outputs and the tick
 * period. Beeps every CFG_PED_BEEP_MS while the pedestrian light is green and
 * stays silent otherwise. Does nothing but integer arithmetic and one LEDC
 * duty write, so it is safe inside the timed path.
 */
void buzzer_pattern_tick(const fsm_out_t *out, uint32_t dt_ms);

/* A single short blocking chirp, used by the lamp test to confirm the buzzer
 * works. Only called from the bench diagnostic, never from the timed path. */
void buzzer_pattern_chirp(void);
