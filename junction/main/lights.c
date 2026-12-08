/*
 * lights.c -- the junction's control task: priority 10, core 1, every 10 ms.
 *
 * The only task on the board that touches a lamp. Each tick it:
 *   1. takes any pending crossing request,
 *   2. drains cmd_q without blocking and acks every command,
 *   3. advances the state machine by the period,
 *   4. writes the 14 lamp GPIOs and the buzzer,
 *   5. toggles the timing probe on IO2,
 *   6. pushes a `state` message on change, and at least every 500 ms.
 *
 * Why priority 10 and core 1: a late tick here means a lamp is wrong, which
 * in a real junction means two approaches green at once. Nothing else on the
 * board has a consequence anywhere near that, so it outranks everything, and
 * it sits on core 1 where the WiFi stack -- which runs its own tasks at
 * priority 23 inside the IDF, far above anything we create -- cannot preempt
 * it at all.
 *
 * Rules this task obeys, from docs/DESIGN.md section 10:
 *   - xTaskDelayUntil(), so the period does not drift with execution time
 *   - never blocks on a queue: cmd_q is read with timeout 0, status_q written
 *     with timeout 0 and drops counted
 *   - no ESP_LOG and no printf anywhere in the timed path
 */

#include "lights.h"

#include <string.h>

#include "freertos/task.h"

#include "driver/gpio.h"
#include "esp_timer.h"

#include "buzzer_pattern.h"
#include "config.h"
#include "lights_fsm.h"
#include "load.h"
#include "pins.h"
#include "rtstats.h"
#include "timing.h"

/* ------------------------------------------------------------ lamp mapping */

/*
 * The 12 vehicle lamps as [approach][light]. Indexing by approach_t and
 * light_t means the output stage is a single lookup per approach and there is
 * no switch statement to get wrong when a wire moves -- the only thing that
 * ever changes is pins.h.
 */
static const gpio_num_t LAMP[APP_COUNT][3] = {
    /*            RED              AMBER              GREEN        */
    [APP_N] = { PIN_N_RED, PIN_N_AMBER, PIN_N_GREEN },
    [APP_E] = { PIN_E_RED, PIN_E_AMBER, PIN_E_GREEN },
    [APP_S] = { PIN_S_RED, PIN_S_AMBER, PIN_S_GREEN },
    [APP_W] = { PIN_W_RED, PIN_W_AMBER, PIN_W_GREEN },
};

static const gpio_num_t PED_LAMP[2] = { PIN_PED_RED, PIN_PED_GREEN };

/* ------------------------------------------------------------ module state */

static QueueHandle_t s_cmd_q;
static QueueHandle_t s_status_q;

/* Set by the pedestrian task, consumed by the control task. See lights.h for
 * why this is a flag rather than a direct call into the FSM. */
static volatile bool s_crossing_requested;

void lights_request_crossing(void)
{
    s_crossing_requested = true;
}

/* ------------------------------------------------------------------ output */

static void gpio_init_outputs(void)
{
    uint64_t mask = 0;

    for (int a = 0; a < APP_COUNT; a++) {
        for (int l = 0; l < 3; l++) {
            mask |= 1ULL << LAMP[a][l];
        }
    }
    mask |= 1ULL << PIN_PED_RED;
    mask |= 1ULL << PIN_PED_GREEN;
    mask |= 1ULL << PIN_PROBE;

    const gpio_config_t cfg = {
        .pin_bit_mask = mask,
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));

    /* Come up with every lamp dark, then the first tick lights the correct
     * set. Leaving them in whatever state the pins powered up in would show a
     * nonsense combination for a few milliseconds. */
    for (int a = 0; a < APP_COUNT; a++) {
        for (int l = 0; l < 3; l++) {
            gpio_set_level(LAMP[a][l], 0);
        }
    }
    gpio_set_level(PIN_PED_RED, 0);
    gpio_set_level(PIN_PED_GREEN, 0);
    gpio_set_level(PIN_PROBE, 0);
}

/* Drive all 14 lamps from one fsm_out_t. All lamps are active high
 * (pin -> 220R -> LED -> GND), so a level of 1 is lit. */
static void drive_lamps(const fsm_out_t *o)
{
    for (int a = 0; a < APP_COUNT; a++) {
        for (int l = 0; l < 3; l++) {
            gpio_set_level(LAMP[a][l], (o->veh[a] == l) ? 1 : 0);
        }
    }
    gpio_set_level(PED_LAMP[0], (o->ped == LIGHT_RED)   ? 1 : 0);
    gpio_set_level(PED_LAMP[1], (o->ped == LIGHT_GREEN) ? 1 : 0);
}

/* ------------------------------------------------------------- lamp test   */

/*
 * The `lamp_test` diagnostic: light every lamp in turn for 300 ms.
 *
 * It runs INSIDE the control task, between ticks, and it deliberately stops
 * the state machine first. Two reasons: a diagnostic that drove the lamps
 * from another task would be fighting the control task for the same GPIOs,
 * and a technician checking lamps wants the junction definitely not running
 * while they do it.
 *
 * It does block the control loop for about 4.8 s, which is why it is only
 * ever reachable by an explicit host command, is acked before it starts, and
 * is documented as a bench tool rather than a runtime feature. The timing
 * statistics are reset afterwards so the capture for the slides is not
 * polluted by it.
 */
static void run_lamp_test(void)
{
    const cmd_msg_t stop = { .type = CMD_STOP };
    fsm_command(&stop);

    for (int a = 0; a < APP_COUNT; a++) {
        for (int l = 0; l < 3; l++) {
            gpio_set_level(LAMP[a][l], 1);
            vTaskDelay(pdMS_TO_TICKS(CFG_LAMP_TEST_MS));
            gpio_set_level(LAMP[a][l], 0);
        }
    }
    for (int i = 0; i < 2; i++) {
        gpio_set_level(PED_LAMP[i], 1);
        vTaskDelay(pdMS_TO_TICKS(CFG_LAMP_TEST_MS));
        gpio_set_level(PED_LAMP[i], 0);
    }

    /* A chirp at the end confirms the buzzer in the same pass. */
    buzzer_pattern_chirp();

    const uint32_t buckets[7] = CFG_TIMING_BUCKETS_US;
    timing_init(buckets, CFG_DEADLINE_MISS_US);
}

/* ----------------------------------------------------------------- status  */

static void push_state(const fsm_out_t *o, uint32_t ms)
{
    status_msg_t m = { .type = MSG_STATE, .ms = ms };

    m.state.approach     = o->approach;
    m.state.light        = o->light;
    m.state.remaining_ms = o->remaining_ms;
    m.state.ped          = o->ped;
    m.state.ped_waiting  = o->ped_waiting;
    m.state.n_active     = o->n_active;
    m.state.rush         = o->rush;
    m.state.running      = o->running;
    m.state.broadcast    = o->broadcast;
    m.state.load         = o->load;
    memcpy(m.state.green_ms, o->green_ms, sizeof(m.state.green_ms));

    /* Timeout 0: if the host link is backed up we lose a telemetry line, and
     * that is always the right trade against being late to a lamp. */
    if (xQueueSend(s_status_q, &m, 0) != pdTRUE) {
        timing_note_drop();
    }
}

static void push_ack(uint32_t id, bool ok, const char *err, uint32_t ms)
{
    status_msg_t m = { .type = MSG_ACK, .ms = ms };
    m.ack.id = id;
    m.ack.ok = ok;
    if (!ok && err != NULL) {
        strncpy(m.ack.err, err, sizeof(m.ack.err) - 1);
    }
    if (xQueueSend(s_status_q, &m, 0) != pdTRUE) {
        timing_note_drop();
    }
}

/* ------------------------------------------------------------- commands    */

/* Returns true if a lamp test was asked for; the caller runs it after the
 * ack has been queued, so the host sees the ack before the 4.8 s pause. */
static bool handle_commands(uint32_t ms)
{
    cmd_msg_t cmd;
    bool      lamp_test = false;

    /* Timeout 0, and a bounded number of commands per tick so that a host
     * flooding the port cannot stretch one tick indefinitely. cmd_q is 8
     * deep, so draining it fully is bounded anyway. */
    while (xQueueReceive(s_cmd_q, &cmd, 0) == pdTRUE) {
        switch (cmd.type) {
        case CMD_STATS:
            rtstats_request_stats();
            push_ack(cmd.id, true, NULL, ms);
            break;

        case CMD_RT:
            rtstats_request_rt();
            push_ack(cmd.id, true, NULL, ms);
            break;

        case CMD_LAMP_TEST:
            lamp_test = true;
            push_ack(cmd.id, true, NULL, ms);
            break;

        case CMD_LOAD: {
            /* The FSM owns the flag because it is reported in `state`, but
             * the hog itself has to be told as well. */
            const fsm_result_t r = fsm_command(&cmd);
            if (r == FSM_OK) {
                load_set(cmd.value != 0);
                timing_set_load(cmd.value != 0);
            }
            push_ack(cmd.id, r == FSM_OK,
                     (r == FSM_ERR_RANGE) ? "range" : "unknown", ms);
            break;
        }

        default: {
            const fsm_result_t r = fsm_command(&cmd);
            push_ack(cmd.id, r == FSM_OK,
                     (r == FSM_ERR_RANGE) ? "range" : "unknown", ms);
            break;
        }
        }
    }
    return lamp_test;
}

/* -------------------------------------------------------------- the task   */

static void lights_task(void *arg)
{
    (void)arg;

    const uint32_t buckets[7] = CFG_TIMING_BUCKETS_US;
    timing_init(buckets, CFG_DEADLINE_MISS_US);

    fsm_init();

    TickType_t last_wake   = xTaskGetTickCount();
    uint32_t   since_state = CFG_STATE_PERIOD_MS;   /* send one immediately */
    bool       probe_level = false;

    for (;;) {
        /*
         * The period is fixed by xTaskDelayUntil() rather than vTaskDelay():
         * the wake-up time is computed from the LAST wake-up, so however long
         * the body takes, the next tick still lands on the 10 ms grid and the
         * error does not accumulate. vTaskDelay() would add the body's
         * execution time to every period and drift for ever.
         */
        xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(CFG_CONTROL_PERIOD_MS));

        timing_tick_begin();

        const uint32_t ms = (uint32_t)(esp_timer_get_time() / 1000);

        /* 1. The pedestrian button, handed over as a single flag. */
        if (s_crossing_requested) {
            s_crossing_requested = false;
            fsm_request_crossing();
        }

        /* 2. Host commands. */
        const bool want_lamp_test = handle_commands(ms);

        /* 3. Advance the machine by exactly one period. */
        const bool changed = fsm_tick(CFG_CONTROL_PERIOD_MS);

        /* 4. Outputs. */
        fsm_out_t out;
        fsm_outputs(&out);
        drive_lamps(&out);
        buzzer_pattern_tick(&out, CFG_CONTROL_PERIOD_MS);

        /* 5. Timing probe: one toggle per tick, so a scope on IO2 shows a
         * 50 Hz square wave (20 ms period) if and only if the loop is
         * holding its 10 ms deadline. */
        probe_level = !probe_level;
        gpio_set_level(PIN_PROBE, probe_level ? 1 : 0);

        /* 6. Telemetry: immediately on a state change, otherwise every
         * 500 ms so a dashboard that connects mid-phase fills in quickly. */
        since_state += CFG_CONTROL_PERIOD_MS;
        if (changed || since_state >= CFG_STATE_PERIOD_MS) {
            since_state = 0;
            push_state(&out, ms);
        }

        timing_tick_end();

        /* Deliberately after timing_tick_end(): the lamp test is a bench
         * diagnostic that stops the junction and blocks for several seconds,
         * so it must not be counted as control-loop execution time. */
        if (want_lamp_test) {
            run_lamp_test();
            last_wake = xTaskGetTickCount();
        }
    }
}

void lights_start(QueueHandle_t cmd_q, QueueHandle_t status_q,
                  const task_cfg_t *cfg)
{
    s_cmd_q    = cmd_q;
    s_status_q = status_q;

    gpio_init_outputs();

    xTaskCreatePinnedToCore(lights_task, "lights", cfg->stack, NULL,
                            cfg->prio, NULL, cfg->core);
}
