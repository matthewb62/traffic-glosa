/*
 * config.h -- every tunable number for the car board.
 *
 * Same rule as the junction: timings, priorities, cores, stack sizes and
 * queue lengths live here and nowhere else.
 */
#pragma once

#include "protocol.h"

/* ------------------------------------------------------- what we watch    */
/*
 * The one constant that says which approach this car is parked on. The two
 * LDRs are physically beside the South lamps (docs/wiring-guide.html), so
 * moving the car to another approach is this line plus moving the tubes.
 */
#define CFG_WATCHED_APPROACH  APP_S

/* ------------------------------------------------- sensing (sec. 6)       */

#define CFG_SENSOR_PERIOD_MS     10u   /* the hard deadline */
/* A period LONGER than this is a missed deadline (DESIGN.md section 10). */
#define CFG_DEADLINE_MISS_US  11000u
#define CFG_TIMING_BUCKETS_US { 9000u, 9900u, 10000u, 10100u, 10500u, 11000u, 20000u }

/* Self-calibrating threshold. We track each channel's running min and max and
 * put the threshold at the midpoint, with hysteresis either side so a reading
 * sitting on the boundary cannot chatter. */
#define CFG_LDR_HYSTERESIS_PCT   10u   /* of the min..max span */
/* Until a channel has seen at least this much spread we do not trust it --
 * a covered sensor, or an approach whose lamp never lights, would otherwise
 * produce a threshold in the middle of pure noise.
 * 100, not 200: on the bench the green LDR's dark reading is a flat 0 under its
 * tube but its lit peak is only ~200, and with the span decaying ~70 counts
 * over one red phase a bar of 200 was cleared only for an instant per green. */
#define CFG_LDR_MIN_SPAN        100u   /* raw ADC counts */
/* Ignore any level change shorter than this. GL5528 LDRs settle in tens of
 * milliseconds and mains lighting flickers at 100 Hz; 50 ms rejects both. */
#define CFG_LDR_DEBOUNCE_MS      50u
/* The tracked min/max decay slowly back towards the current reading so that a
 * one-off stray value (a torch, a hand) does not widen the span forever. */
#define CFG_LDR_DECAY_PER_SEC     2u   /* raw counts per second */

/* ADC attenuation: 12 dB gives roughly 0.15-2.45 V of usable range, which
 * covers the whole swing of a 10k divider fed from 3V3. */
#define CFG_ADC_ATTEN  ADC_ATTEN_DB_12

/* ------------------------------------------------- prediction (sec. 6)    */

#define CFG_PRED_PERIOD_MS      200u   /* `pred` message rate */
#define CFG_INDICATOR_PERIOD_MS 100u

/* Smoothing for the cycle-length estimate. 1/4 weight on each new
 * observation: fast enough to settle inside three cycles, slow enough that
 * one jittery measurement does not move the countdown visibly. */
#define CFG_CYCLE_EWMA_NUM        1
#define CFG_CYCLE_EWMA_DEN        4

/* If an observed cycle differs from the estimate by more than this, the
 * junction's timing has been changed rather than merely jittered, so we
 * re-seed the estimate instead of averaging the old value in for minutes. */
#define CFG_CYCLE_RESEED_PCT     30u

/* Confidence is 0 until this many full cycles have been observed, and reaches
 * its ceiling at CFG_CONF_FULL_CYCLES. */
#define CFG_CONF_MIN_CYCLES       2u
#define CFG_CONF_FULL_CYCLES      6u

/* A broadcast packet older than this is stale and we fall back to the learned
 * model. At a 5 Hz broadcast rate this tolerates four lost packets. */
#define CFG_BROADCAST_FRESH_MS  1000u

/* ------------------------------------------------- indicator (sec. 4)     */

/* Beep and flash fast in the last few seconds before predicted green. */
#define CFG_COUNTDOWN_BEEP_MS   3000u  /* start beeping this long before green */
#define CFG_BLINK_SLOW_MS        800u  /* >10 s away   */
#define CFG_BLINK_FAST_MS        150u  /* <3 s away    */
#define CFG_BLINK_HORIZON_MS   10000u  /* blink rate interpolates below this */

/* ------------------------------------------------------- tasks (sec. 9)   */
/*
 *  10 sensor    -- periodic acquisition; a late sample is a lost edge, and a
 *                  lost edge corrupts the learned cycle
 *   6 predict   -- event-driven and short; must keep up with the sensor but
 *                  the sensor must never wait for it
 *   5 indicator -- human-visible output, 100 ms is imperceptibly fast
 *   5 comms     -- host link
 *   3 mqtt      -- slow network
 *   2 rtstats   -- reporting only
 */
#define CFG_PRIO_SENSOR      10
#define CFG_PRIO_PREDICT      6
#define CFG_PRIO_INDICATOR    5
#define CFG_PRIO_COMMS        5
#define CFG_PRIO_MQTT         3
#define CFG_PRIO_RTSTATS      2

/* Same split as the junction: acquisition and prediction on core 1,
 * everything with a radio in it on core 0. */
#define CFG_CORE_REALTIME     1
#define CFG_CORE_COMMS        0

#define CFG_STACK_COMMS      4096   /* holds a PROTO_RT_LINE_MAX line buffer */
#define CFG_STACK_RTSTATS    4096   /* vTaskGetRunTimeStats() needs room     */
#define CFG_STACK_SENSOR     3072
#define CFG_STACK_PREDICT    3072
#define CFG_STACK_INDICATOR  2048
#define CFG_STACK_RESET_BTN  2048
#define CFG_STACK_MQTT       3072   /* holds one PROTO_LINE_MAX line       */

/* ------------------------------------------------------- queues (sec. 9)  */
/*
 * event_q  sensor task -> predict task: one entry per debounced LDR edge.
 *          16 deep because edges arrive in pairs (green off / red on) and we
 *          would rather buffer a burst than have the sensor task block.
 */
#define CFG_Q_LEN_EVENT  16
#define CFG_Q_LEN_CMD     8
#define CFG_Q_LEN_STATUS 16

/* ------------------------------------------------------- peripherals      */

#define CFG_BUZZER_FREQ_HZ   2000
#define CFG_BUZZER_LEDC_TIMER   0
#define CFG_BUZZER_LEDC_CHANNEL 0

#define CFG_BUTTON_DEBOUNCE_MS  50u
