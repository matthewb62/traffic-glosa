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
 * Why priority 10 and core 1: a late tick here means a lamp changes late, and
 * this is the only task with a hard 10 ms deadline. (Lateness can never show
 * two greens: fsm_outputs() sets every approach red, then lights at most one.)
 * So it outranks everything we create, and it sits on core 1 where the WiFi
 * stack -- which runs its own tasks at priority 23 inside the IDF, far above
 * anything we create -- cannot preempt it at all.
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

#include <stdio.h>

#include "driver/gpio.h"
#include "esp_timer.h"

#include "buzzer_pattern.h"
#include "config.h"
#include "espnow_tx.h"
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

/* Names only for the pin_dump diagnostic, in the same order as LAMP[][]. */
static const char *const LAMP_NAME[APP_COUNT][3] = {
    [APP_N] = { "N red", "N amber", "N green" },
    [APP_E] = { "E red", "E amber", "E green" },
    [APP_S] = { "S red", "S amber", "S green" },
    [APP_W] = { "W red", "W amber", "W green" },
};

/*
 * Whether we last asked each lamp to be LIT -- not the pin level.
 *
 * The distinction matters since the greens went active low: for them, lit
 * means the pin is pulled to GND, so a commanded 1 should read back as pad 0.
 * Storing intent rather than level keeps this array meaningful for both
 * wirings, and lamp_write() is the single place that converts one to the
 * other.
 *
 * Kept so that pin_dump can print commanded-vs-actual side by side. That one
 * comparison separates two faults that look identical from outside the box:
 * "our code is asking for this lamp" versus "something else is driving the
 * pad". See the pin_dump_diag() comment below for how to read it on an
 * active-low pin, where a dark lamp can legitimately read either level.
 */
static uint8_t s_commanded[GPIO_NUM_MAX];

/* The green lamps: wired 5V -> 220R -> LED -> pin, so they are ACTIVE LOW and
 * driven open-drain (see pins.h for why). Zero if LAMP_GREEN_ACTIVE_LOW is 0. */
static uint64_t green_mask(void)
{
    uint64_t mask = 0;
#if LAMP_GREEN_ACTIVE_LOW
    for (int a = 0; a < APP_COUNT; a++) {
        mask |= 1ULL << LAMP[a][LIGHT_GREEN];
    }
    mask |= 1ULL << PIN_PED_GREEN;
#endif
    return mask;
}

static inline bool lamp_active_low(gpio_num_t pin)
{
    return (green_mask() & (1ULL << pin)) != 0;
}

/*
 * Every write to a lamp goes through here, so s_commanded can never drift out
 * of step with the hardware. `on` is whether the lamp should be LIT; this is
 * the one place that turns that into a pin level, so nothing else in the file
 * needs to know which lamps are active low.
 */
static inline void lamp_write(gpio_num_t pin, int on)
{
    s_commanded[pin] = (uint8_t)(on ? 1 : 0);
    if (lamp_active_low(pin)) {
        gpio_set_level(pin, on ? 0 : 1);   /* 0 = sink current = lit */
    } else {
        gpio_set_level(pin, on ? 1 : 0);
    }
}

/* The pins pin_dump reports on: all 14 lamps plus the buzzer. */
static uint64_t diag_mask(void)
{
    uint64_t mask = 0;
    for (int a = 0; a < APP_COUNT; a++) {
        for (int l = 0; l < 3; l++) {
            mask |= 1ULL << LAMP[a][l];
        }
    }
    mask |= 1ULL << PIN_PED_RED;
    mask |= 1ULL << PIN_PED_GREEN;
    mask |= 1ULL << PIN_BUZZER;
    return mask;
}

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

    const uint64_t greens = green_mask();

    /*
     * Load "released" (1) into the greens' output latches BEFORE they become
     * outputs. The latch powers up at 0, and 0 on an open-drain green means
     * "pull to GND" -- i.e. lit -- so configuring first would flash every
     * green on for the moment between gpio_config() and the first write.
     */
    for (int pin = 0; pin < GPIO_NUM_MAX; pin++) {
        if (greens & (1ULL << pin)) {
            gpio_set_level((gpio_num_t)pin, 1);
        }
    }

    const gpio_config_t cfg = {
        .pin_bit_mask = mask & ~greens,
        /*
         * INPUT_OUTPUT, not OUTPUT. On the ESP32 a pin configured output-only
         * has its input buffer disabled, and gpio_get_level() then always
         * reads 0 no matter what the pad is actually doing. Enabling the
         * input buffer costs nothing for driving an LED and is what lets
         * pin_dump read the real pad state back -- without it the diagnostic
         * would cheerfully report 0 on a pin that is sitting at 3.3 V.
         */
        .mode         = GPIO_MODE_INPUT_OUTPUT,
        /* Explicitly off. An internal pull-up on a pin wired
         * pin -> 220R -> LED -> GND sources ~70 uA, which is not enough to
         * light an LED properly but is easily enough to make it glow faintly
         * in a dim room. */
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));

    if (greens != 0) {
        /*
         * The greens: open-drain, so the pin can only pull to GND or let go.
         * It must never drive 3.3 V against a pad that the 5 V side is
         * holding at ~2.2-3.2 V. Input buffer on for pin_dump, as above, and
         * pulls off: the pad is held up through the LED, and an internal
         * pull-up to 3.3 V would only add a path between the two supplies.
         */
        const gpio_config_t od = {
            .pin_bit_mask = greens,
            .mode         = GPIO_MODE_INPUT_OUTPUT_OD,
            .pull_up_en   = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type    = GPIO_INTR_DISABLE,
        };
        ESP_ERROR_CHECK(gpio_config(&od));
    }

    /* Come up with every lamp dark, then the first tick lights the correct
     * set. Leaving them in whatever state the pins powered up in would show a
     * nonsense combination for a few milliseconds. */
    for (int a = 0; a < APP_COUNT; a++) {
        for (int l = 0; l < 3; l++) {
            lamp_write(LAMP[a][l], 0);
        }
    }
    lamp_write(PIN_PED_RED, 0);
    lamp_write(PIN_PED_GREEN, 0);
    lamp_write(PIN_PROBE, 0);
}

/* Drive all 14 lamps from one fsm_out_t. 1 here means "lit"; lamp_write()
 * handles the greens being active low. */
static void drive_lamps(const fsm_out_t *o)
{
    for (int a = 0; a < APP_COUNT; a++) {
        for (int l = 0; l < 3; l++) {
            lamp_write(LAMP[a][l], (o->veh[a] == l) ? 1 : 0);
        }
    }
    lamp_write(PED_LAMP[0], (o->ped == LIGHT_RED)   ? 1 : 0);
    lamp_write(PED_LAMP[1], (o->ped == LIGHT_GREEN) ? 1 : 0);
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
/* Every lamp dark. Without this, whatever phase was showing when the test
 * was asked for would stay lit underneath it. */
static void all_lamps_off(void)
{
    for (int a = 0; a < APP_COUNT; a++) {
        for (int l = 0; l < 3; l++) {
            lamp_write(LAMP[a][l], 0);
        }
    }
    lamp_write(PED_LAMP[0], 0);
    lamp_write(PED_LAMP[1], 0);
}

/*
 * The one-approach variant, for chasing a wiring fault on a single head.
 * Every other lamp on the board is dark throughout, and each step drives
 * exactly ONE pin of the head high (or none), for CFG_LAMP_SOLO_MS:
 *
 *   1. all dark      2. red only      3. amber only
 *   4. green only    5. all dark
 *
 * Because only one pin is ever high, any second LED that glows during a step
 * is being fed by a sneak path on the breadboard, not by the firmware. The
 * console prints the same schedule so you know which step you are looking at.
 */
static void run_lamp_test_one(approach_t a)
{
    all_lamps_off();
    vTaskDelay(pdMS_TO_TICKS(CFG_LAMP_SOLO_MS));

    for (int l = 0; l < 3; l++) {
        lamp_write(LAMP[a][l], 1);
        vTaskDelay(pdMS_TO_TICKS(CFG_LAMP_SOLO_MS));
        lamp_write(LAMP[a][l], 0);
    }

    vTaskDelay(pdMS_TO_TICKS(CFG_LAMP_SOLO_MS));
}

/* `which` is an approach, or APP_COUNT for the full all-lamps test. */
static void run_lamp_test(approach_t which)
{
    const cmd_msg_t stop = { .type = CMD_STOP };
    fsm_command(&stop);

    if (which < APP_COUNT) {
        run_lamp_test_one(which);
        timing_request_reset();
        return;
    }

    all_lamps_off();

    for (int a = 0; a < APP_COUNT; a++) {
        for (int l = 0; l < 3; l++) {
            lamp_write(LAMP[a][l], 1);
            vTaskDelay(pdMS_TO_TICKS(CFG_LAMP_TEST_MS));
            lamp_write(LAMP[a][l], 0);
        }
    }
    for (int i = 0; i < 2; i++) {
        lamp_write(PED_LAMP[i], 1);
        vTaskDelay(pdMS_TO_TICKS(CFG_LAMP_TEST_MS));
        lamp_write(PED_LAMP[i], 0);
    }

    /* A chirp at the end confirms the buzzer in the same pass. */
    buzzer_pattern_chirp();

    /*
     * Throw away the measurements this diagnostic just polluted.
     *
     * timing_request_reset(), NOT timing_init(): re-initialising would also
     * wipe the `load` label, so a stats line captured after running a lamp
     * test while the hog was on would have claimed load:false. That label is
     * the entire point of the load test -- a timing capture that does not say
     * whether the hog was running proves nothing.
     */
    timing_request_reset();
}

/* ------------------------------------------------------------- pin_dump   */

/*
 * The pin_dump diagnostic (host command {"t":"cmd","id":N,"cmd":"pin_dump"}).
 *
 * Runs on the REPORTING task (priority 2, core 0), not in the control loop.
 * gpio_dump_io_configuration() writes a screenful to stdout, which is exactly
 * the kind of thing a 10 ms control loop must never do, so the control task
 * only sets a flag and this runs where printing is allowed.
 *
 * It prints two things:
 *   1. our own commanded-vs-actual table, which is the fast answer, and
 *   2. the IDF's full register dump: direction, pull-up/pull-down, drive
 *      strength, open-drain, sleep settings and -- the one that matters for a
 *      pin like IO18 that doubles as VSPI CLK -- whether the pad is on its
 *      GPIO function or has been claimed by a peripheral through the GPIO
 *      matrix.
 *
 * How to read the commanded-vs-actual column:
 *   cmd 1, pad 1  lamp is meant to be lit, and is driven high. Normal.
 *   cmd 0, pad 0  lamp is meant to be dark, and is driven low. Normal.
 *   cmd 0, pad 1  WE are not driving it high but something is holding it up:
 *                 an internal pull-up, or a peripheral on that pad. The
 *                 register dump below says which.
 *   cmd 1, pad 0  driven high but the pad is low: the pin is loaded down or
 *                 damaged.
 * A faint glow with cmd 0 and pad 0 is NOT the ESP32 sourcing current -- look
 * at the breadboard for a sneak path instead.
 *
 * Greens (active low, marked "AL") read the other way round: lit means the pin
 * is pulling to GND, so cmd 1 should read pad 0. Dark means the pin has let
 * go and the pad floats at 5 V minus the LED drop, an estimated 2.2-3.2 V,
 * around the ESP32's input-high threshold (~2.5 V) -- so a dark green may
 * read 0 or 1 and neither is a fault. Only "cmd 1, pad 1" (told to sink, but
 * the pad is high) is flagged for a green.
 */
static void pin_dump_diag(void)
{
    const uint64_t mask = diag_mask();

    printf("\n==== pin_dump: junction lamp pins ====\n");
    printf("%-10s %5s  %-9s %-9s\n",
           "lamp", "gpio", "commanded", "pad reads");

    for (int a = 0; a < APP_COUNT; a++) {
        for (int l = 0; l < 3; l++) {
            const gpio_num_t pin   = LAMP[a][l];
            const int        pad   = gpio_get_level(pin);
            const unsigned   want  = s_commanded[pin];
            const bool       al    = lamp_active_low(pin);
            const char      *warn  = "";
            if (!al && want == 0u && pad == 1) {
                warn = "   <-- HELD HIGH BY SOMETHING ELSE";
            } else if (al && want == 1u && pad == 1) {
                warn = "   <-- AL: TOLD TO SINK BUT PAD IS HIGH";
            }
            printf("%-10s %5d  %-9u %-9d%s%s\n",
                   LAMP_NAME[a][l], (int)pin, want, pad,
                   al ? "AL" : "", warn);
        }
    }
    printf("%-10s %5d  %-9u %-9d\n", "ped red", (int)PIN_PED_RED,
           (unsigned)s_commanded[PIN_PED_RED], gpio_get_level(PIN_PED_RED));
    printf("%-10s %5d  %-9u %-9d%s\n", "ped green", (int)PIN_PED_GREEN,
           (unsigned)s_commanded[PIN_PED_GREEN], gpio_get_level(PIN_PED_GREEN),
           lamp_active_low(PIN_PED_GREEN) ? "AL" : "");
    printf("%-10s %5d  %-9s %-9d\n", "buzzer", (int)PIN_BUZZER,
           "(LEDC)", gpio_get_level(PIN_BUZZER));

    printf("\n---- gpio_dump_io_configuration ----\n");
    const esp_err_t err = gpio_dump_io_configuration(stdout, mask);
    if (err != ESP_OK) {
        printf("gpio_dump_io_configuration failed: %d\n", (int)err);
    }
    printf("==== end pin_dump ====\n\n");
    fflush(stdout);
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

/* Returns true if a lamp test was asked for, with the approach to test (or
 * APP_COUNT for all) in *lamp_test_which. The caller runs it after the ack has
 * been queued, so the host sees the ack before the pause. */
static bool handle_commands(uint32_t ms, approach_t *lamp_test_which)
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
            lamp_test        = true;
            *lamp_test_which = cmd.approach;
            push_ack(cmd.id, true, NULL, ms);
            break;

        case CMD_PIN_DUMP:
            /* Handed to the reporting task: it prints, so it must not run
             * here. The junction keeps cycling throughout, which is
             * deliberate -- we want the pins dumped in whatever state they
             * are actually in, not in a state the diagnostic forced. */
            rtstats_request_diag();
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
    approach_t lamp_test_which = APP_COUNT;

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
        const bool want_lamp_test = handle_commands(ms, &lamp_test_which);

        /* 3. Advance the machine by exactly one period. */
        const bool changed = fsm_tick(CFG_CONTROL_PERIOD_MS);

        /* 4. Outputs. */
        fsm_out_t out;
        fsm_outputs(&out);
        drive_lamps(&out);
        buzzer_pattern_tick(&out, CFG_CONTROL_PERIOD_MS);

        /* 5. Connected mode: hand the phase to the broadcaster. Builds the
         * packet here, in the one task that owns the FSM, and hands it over
         * with a non-blocking mailbox write -- see espnow_tx.c for why it
         * cannot be a mutex. Done every tick regardless of whether broadcast
         * is on, so switching it on mid-demo takes effect immediately. */
        espnow_phase_t phase = {
            .version      = ESPNOW_PHASE_VERSION,
            .approach     = (uint8_t)out.approach,
            .light        = (uint8_t)out.light,
            .remaining_ms = out.remaining_ms,
            .seq          = 0,   /* stamped by espnow_tx at transmission */
        };
        /*
         * Via a local array, not fsm_green_in_ms(phase.green_in_ms) directly.
         * espnow_phase_t is __attribute__((packed)) so that its layout is the
         * wire format, and that puts green_in_ms at byte offset 7 -- not a
         * 4-byte boundary. Handing that address to a function expecting a
         * normal int32_t array would have it doing unaligned 32-bit writes,
         * which on Xtensa traps into the alignment exception handler rather
         * than just being slow. Writing to an aligned local and memcpy()ing
         * in is correct and costs 16 bytes of stack. The compiler catches
         * this one for us (-Werror=address-of-packed-member); it is worth
         * knowing about because the same trap applies to any pointer taken
         * into a packed struct.
         */
        int32_t green_in[APP_COUNT];
        fsm_green_in_ms(green_in);
        memcpy(phase.green_in_ms, green_in, sizeof(green_in));

        espnow_tx_publish(&phase, out.broadcast);

        /* 6. Timing probe: one toggle per tick, so a scope on IO2 shows a
         * 50 Hz square wave (20 ms period) if and only if the loop is
         * holding its 10 ms deadline. */
        probe_level = !probe_level;
        gpio_set_level(PIN_PROBE, probe_level ? 1 : 0);

        /* 7. Telemetry: immediately on a state change, otherwise every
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
            run_lamp_test(lamp_test_which);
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

    /* The reporting task runs this when a pin_dump command arrives. */
    rtstats_set_diag(pin_dump_diag);

    xTaskCreatePinnedToCore(lights_task, "lights", cfg->stack, NULL,
                            cfg->prio, NULL, cfg->core);
}
