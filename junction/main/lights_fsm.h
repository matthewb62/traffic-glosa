/*
 * lights_fsm.h -- the junction's traffic light state machine.
 *
 * PURE LOGIC. This module contains no FreeRTOS calls, no GPIO access, no
 * logging and no notion of wall-clock time. It is driven entirely by
 * fsm_tick(dt_ms), which is why the whole of docs/DESIGN.md section 5 can be
 * unit-tested on a laptop in test/test_lights_fsm.c -- including cases that
 * are awkward to reach on real hardware, such as a 30-second green or a
 * button press landing in the same tick as a phase change.
 *
 * The real-time task that drives it is junction/lights.c.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "protocol.h"

/* ------------------------------------------------------------------ states */
/*
 * The cycle for one approach is GREEN -> AMBER -> ALL_RED, and then either the
 * next approach's GREEN or, if the crossing has been requested, the
 * pedestrian phase. Keeping ALL_RED as its own state rather than folding it
 * into AMBER is what makes the crossing insertion a single decision at one
 * point in the machine.
 */
typedef enum {
    FSM_STOPPED,       /* every vehicle lamp red, pedestrian red */
    FSM_GREEN,         /* served approach green                  */
    FSM_AMBER,         /* served approach amber                  */
    FSM_ALL_RED,       /* clearance gap after every amber        */
    FSM_PED_GREEN,     /* crossing running                       */
    FSM_PED_ALL_RED,   /* clearance gap after the crossing       */
    FSM_STATE_COUNT
} fsm_state_t;

/* Everything an observer needs, filled by one call. lights.c uses it both to
 * drive the GPIOs and to build the `state` message, so the lamps and the
 * dashboard can never disagree. */
typedef struct {
    light_t    veh[APP_COUNT];      /* lamp shown on each approach   */
    light_t    ped;                 /* pedestrian head               */
    fsm_state_t state;
    approach_t approach;            /* the approach being served     */
    light_t    light;               /* its lamp (RED in every gap)   */
    uint32_t   remaining_ms;        /* left in the current state     */
    bool       ped_waiting;         /* crossing latched, not yet run */
    uint8_t    n_active;
    bool       rush, running, broadcast, load;
    uint32_t   green_ms[APP_COUNT]; /* configured, not necessarily in force yet */
} fsm_out_t;

/* fsm_command() result, mapped straight onto the ack's `err` string. */
typedef enum {
    FSM_OK,
    FSM_ERR_RANGE,     /* a value outside its permitted range */
    FSM_ERR_UNKNOWN    /* not a command this machine owns     */
} fsm_result_t;

/* ----------------------------------------------------------------- the API */

/* Reset to defaults: stopped, 4 approaches, 5 s greens, normal mode,
 * broadcast on, load off. */
void fsm_init(void);

/*
 * Advance by dt_ms milliseconds. dt is a DELTA, not an absolute time: the
 * control task passes its own measured period, and a test can pass any step
 * it likes. Steps larger than one state's duration are handled, so a test can
 * jump a whole cycle in one call.
 *
 * Returns true if the state changed, which is the control task's cue to push
 * a `state` message immediately rather than waiting for the 500 ms refresh.
 */
bool fsm_tick(uint32_t dt_ms);

/* Apply a host command. Timing changes are stored and come into force at the
 * affected approach's NEXT green, never by shortening a green already being
 * shown -- cutting a green short is exactly the kind of thing that puts two
 * cars into the middle of a junction at once. */
fsm_result_t fsm_command(const cmd_msg_t *cmd);

/* Latch a crossing request. Called from the debounced button handler. Repeat
 * presses before the crossing runs, and any press while it is running, are
 * ignored. */
void fsm_request_crossing(void);

/* Read the current outputs. */
void fsm_outputs(fsm_out_t *out);

/*
 * Milliseconds until each approach's next green, for the ESP-NOW broadcast:
 *   0  while that approach is green now
 *  -1  if the approach is inactive, or the junction is stopped, so the car
 *      cannot be given a number at all
 * This is the connected-mode counterpart of what the car's model has to
 * work out by watching, which is why both are driven from the same constants.
 */
void fsm_green_in_ms(int32_t out[APP_COUNT]);

/* True if approach `a` is served in the current rotation. */
bool fsm_approach_active(approach_t a);
