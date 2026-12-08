/*
 * predict_model.h -- the GLOSA learning model.
 *
 * PURE LOGIC. No FreeRTOS, no ADC, no clock of its own: it is fed timestamped
 * edges and asked questions. That is what lets the whole of docs/DESIGN.md
 * section 6 be tested on a laptop against generated cycles, jitter, dropped
 * edges and mid-run timing changes -- none of which can be reproduced
 * reliably by standing in front of a real traffic light.
 *
 * WHAT IT IS DOING, in one paragraph:
 *
 * The car can see only two things: whether the watched approach's red lamp is
 * lit, and whether its green lamp is lit. From that it has to work out when
 * the light will next turn green. The key observation is that the time
 * between consecutive green-on events IS the cycle length, so the model keeps
 * a smoothed estimate of that interval and counts forward from the last
 * green. This is the part that makes the project work at junctions that
 * broadcast nothing at all.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "protocol.h"

/* What the model currently believes. */
typedef struct {
    light_t  light;          /* what the watched approach is showing now    */
    int32_t  eta_green_ms;   /* -1 when genuinely unknown                   */
    uint8_t  conf_pct;       /* 0-100                                       */
    uint16_t cycles;         /* full cycles observed since the last reset   */
    uint32_t cycle_ms;       /* current smoothed cycle estimate (0 if none) */
    uint32_t green_ms;       /* smoothed observed green duration            */
} model_out_t;

/* Forget everything. Called at startup and by `reset_model` / the button. */
void model_reset(void);

/*
 * Feed one debounced lamp edge. `lamp` is LIGHT_RED or LIGHT_GREEN (which
 * sensor), `on` is the new level, `t_us` is when the edge happened.
 *
 * Edges must be fed in time order; the sensor task produces them that way.
 */
void model_on_edge(light_t lamp, bool on, int64_t t_us);

/* Ask the model what it thinks, as of `now_us`. */
void model_query(int64_t now_us, model_out_t *out);

/* True once the model has enough history to give a number at all. */
bool model_ready(void);

/* Confidence in the current estimate, 0-100. Exposed separately because the
 * indicator wants it without building a whole model_out_t. */
uint8_t model_confidence_pct(void);
