/*
 * config.h -- every tunable number for the junction board: timings, task
 * priorities, core assignments, stack sizes and queue lengths.
 *
 * Nothing outside this file contains a magic number for any of those, so the
 * whole real-time design can be read off one page -- which is also how it gets
 * explained in the interview.
 */
#pragma once

/* ------------------------------------------------- traffic timing (sec. 5) */

#define CFG_GREEN_MS_DEFAULT   5000u   /* per approach, host-adjustable */
#define CFG_GREEN_MS_MIN       2000u   /* set_timing is rejected outside */
#define CFG_GREEN_MS_MAX      30000u   /* this range, with err:"range"   */
#define CFG_AMBER_MS           3000u   /* fixed */
#define CFG_ALL_RED_MS         2000u   /* fixed gap after every amber    */
#define CFG_PED_GREEN_MS       6000u
#define CFG_PED_BEEP_MS         500u   /* buzzer period during ped green */
#define CFG_RUSH_N_GREEN_MS  10000u    /* rush mode: North only          */

#define CFG_N_APPROACHES_DEFAULT  4    /* 2 = N,E   3 = N,E,S   4 = all  */

/* Debounce for the crossing button, applied in the handler task (never in
 * the ISR). 50 ms comfortably outrides a tactile switch's contact bounce. */
#define CFG_BUTTON_DEBOUNCE_MS    50u

/* Each lamp in the lamp_test diagnostic stays on this long. */
#define CFG_LAMP_TEST_MS         300u

/* lamp_test on ONE approach: each step is held this long, slow enough to see
 * a faint glow and say which lamp it is in. Five steps, so 25 s in all. */
#define CFG_LAMP_SOLO_MS        5000u

/* ------------------------------------------------- control loop (sec. 10) */

#define CFG_CONTROL_PERIOD_MS     10u  /* the hard deadline */
/* A period LONGER than this is a missed deadline (docs/DESIGN.md section 10
 * defines it as "> 11 ms"): one full tick of slack at a 1000 Hz tick rate, so
 * normal jitter does not register as a miss. */
#define CFG_DEADLINE_MISS_US   11000u

/* Seven ascending upper bounds -> eight histogram buckets, centred on the
 * 10 000 us target so the shape of the jitter is visible at a glance. */
#define CFG_TIMING_BUCKETS_US { 9000u, 9900u, 10000u, 10100u, 10500u, 11000u, 20000u }

/* State is pushed to the host on every change, and at least this often even
 * when nothing changes, so a freshly connected dashboard fills in quickly. */
#define CFG_STATE_PERIOD_MS     500u

/* ------------------------------------------------------- tasks (sec. 9)   */
/*
 * Priorities. Higher number = higher priority (FreeRTOS convention).
 * The gaps are deliberate: they leave room to insert a task without
 * reshuffling everything, and they make the ordering obvious when reading
 * a `rt` dump.
 *
 *  10 lights     -- safety-critical: a missed tick means a wrong lamp
 *   8 pedestrian -- must feel instant to a person, but is event-driven
 *   5 comms      -- the host link; a late status line costs nothing
 *   4 espnow     -- "nice to have" connected mode
 *   3 mqtt       -- slow, bursty, and allowed to stall for seconds
 *   2 rtstats    -- pure reporting
 *   1 load       -- the test hog: proves the above ordering actually holds
 */
#define CFG_PRIO_LIGHTS      10
#define CFG_PRIO_PEDESTRIAN   8
#define CFG_PRIO_COMMS        5
#define CFG_PRIO_ESPNOW       4
#define CFG_PRIO_MQTT         3
#define CFG_PRIO_RTSTATS      2
#define CFG_PRIO_LOAD         1

/*
 * Core pinning (the spec's ESP32 stretch goal). Core 1 runs only our
 * real-time work; core 0 runs the WiFi/BT stack, lwIP and all of our
 * networking. That way a WiFi reconnect storm -- which runs at priority 23
 * inside the IDF -- cannot preempt the light controller at all, because it
 * is on the other core.
 *
 * The load hog is pinned to core 1 on purpose: putting it on the quiet core
 * would prove nothing. It has to compete with the control loop for the same
 * core and still lose.
 */
#define CFG_CORE_REALTIME     1
#define CFG_CORE_COMMS        0

/* Stack sizes in bytes. Measured with uxTaskGetStackHighWaterMark() and
 * reported in the `rt` message; see docs/RESOURCES.md for the measured
 * high-water marks behind these numbers. */
#define CFG_STACK_COMMS      4096   /* holds a PROTO_RT_LINE_MAX line buffer */
#define CFG_STACK_RTSTATS    4096   /* vTaskGetRunTimeStats() needs room     */
#define CFG_STACK_LIGHTS     3072
#define CFG_STACK_PEDESTRIAN 2048
#define CFG_STACK_ESPNOW     3072
#define CFG_STACK_MQTT       3072   /* holds one PROTO_LINE_MAX line       */
#define CFG_STACK_LOAD       1024

/* ------------------------------------------------------- queues (sec. 9)  */
/*
 * cmd_q    host/MQTT commands in  -> the lights task drains it every tick
 * status_q telemetry out          -> the comms TX task serialises it
 * Both are written with timeout 0 from the control task, which is why the
 * depths matter: 8 commands is more than a human can issue in one tick, and
 * 16 status messages absorbs a burst without ever making the loop wait.
 */
#define CFG_Q_LEN_CMD     8
#define CFG_Q_LEN_STATUS 16

/* ------------------------------------------------------- peripherals      */

#define CFG_BUZZER_FREQ_HZ   2000   /* works for an active or passive buzzer */
#define CFG_BUZZER_LEDC_TIMER   0
#define CFG_BUZZER_LEDC_CHANNEL 0

#define CFG_ESPNOW_PERIOD_MS  200   /* 5 Hz broadcast */
