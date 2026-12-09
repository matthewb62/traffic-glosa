/*
 * test_lights_fsm.c -- host tests for the junction state machine.
 *
 * Covers docs/DESIGN.md section 5. The FSM is pure C with no FreeRTOS, no
 * GPIO and no clock precisely so that all of this can run on a laptop: a
 * 30-second green, a button press landing in the same tick as a phase change,
 * or a crossing inserted into a three-approach rotation are all awkward to
 * reproduce on the bench and trivial here.
 *
 * Time is advanced in 10 ms steps, the same period the real control task
 * uses, so the tests exercise the machine exactly as the hardware drives it.
 */

#include <stdio.h>

#include "lights_fsm.h"
#include "test_util.h"

#define STEP 10u

/* ----------------------------------------------------------------- helpers */

static fsm_out_t out_now(void)
{
    fsm_out_t o;
    fsm_outputs(&o);
    return o;
}

static void step_ms(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += STEP) {
        fsm_tick(STEP);
    }
}

static void cmd(cmd_type_t type, uint32_t value)
{
    const cmd_msg_t c = { .type = type, .value = value };
    fsm_command(&c);
}

static fsm_result_t cmd_timing(approach_t a, uint32_t green_ms)
{
    const cmd_msg_t c = {
        .type = CMD_SET_TIMING, .approach = a, .value = green_ms
    };
    return fsm_command(&c);
}

static void start_running(void)
{
    fsm_init();
    cmd(CMD_START, 0);
}

/* Advance until approach `a` STOPS showing `light`. */
static long advance_past(approach_t a, light_t light, uint32_t limit_ms)
{
    for (uint32_t t = 0; t <= limit_ms; t += STEP) {
        if (out_now().veh[a] != light) {
            return (long)t;
        }
        fsm_tick(STEP);
    }
    return -1;
}

/* Time from now until approach `a` next STARTS showing `light` -- i.e. a full
 * cycle if it is showing it right now. Needed because advance_until() quite
 * correctly returns 0 when the lamp is already lit. */
static long time_to_next(approach_t a, light_t light, uint32_t limit_ms)
{
    const long past = advance_past(a, light, limit_ms);
    if (past < 0) { return -1; }
    long until = 0;
    for (uint32_t t = 0; t <= limit_ms; t += STEP) {
        if (out_now().veh[a] == light) { until = (long)t; break; }
        fsm_tick(STEP);
    }
    return past + until;
}

/* Advance until the served approach shows `light`, up to a limit. Returns the
 * elapsed milliseconds, or -1 if it never happened. */
static long advance_until(approach_t a, light_t light, uint32_t limit_ms)
{
    for (uint32_t t = 0; t <= limit_ms; t += STEP) {
        const fsm_out_t o = out_now();
        if (o.veh[a] == light) {
            return (long)t;
        }
        fsm_tick(STEP);
    }
    return -1;
}

/* How long the current lamp state on `a` lasts from here. */
static long measure_phase(approach_t a, light_t light, uint32_t limit_ms)
{
    uint32_t t = 0;
    while (t <= limit_ms && out_now().veh[a] == light) {
        fsm_tick(STEP);
        t += STEP;
    }
    return (t > limit_ms) ? -1 : (long)t;
}

/* --------------------------------------------------- phase order and timing */

/* The rotation for a given approach count, recorded by watching which
 * approach goes green next. */
static void check_order(uint32_t n_active, const approach_t *expect, int count)
{
    start_running();
    cmd(CMD_SET_APPROACHES, n_active);

    /* fsm_init + start puts North green immediately. */
    TU_EQ(out_now().veh[APP_N], LIGHT_GREEN);

    approach_t seen[8];
    int        got = 0;
    approach_t last = APP_N;
    seen[got++] = APP_N;

    /* Two full laps, so a rotation that is right once but drifts is caught. */
    for (int i = 0; i < count * 2 && got < 8; i++) {
        /* run to the next green that is not the one we are already in */
        for (uint32_t t = 0; t < 120000u; t += STEP) {
            fsm_tick(STEP);
            const fsm_out_t o = out_now();
            if (o.state == FSM_GREEN && o.approach != last) {
                last = o.approach;
                if (got < 8) {
                    seen[got++] = o.approach;
                }
                break;
            }
        }
    }

    for (int i = 0; i < count && i < got; i++) {
        TU_EQ(seen[i], expect[i % count]);
    }
    /* second lap must repeat the first */
    for (int i = count; i < count * 2 && i < got; i++) {
        TU_EQ(seen[i], expect[i % count]);
    }
}

static void test_phase_order(void)
{
    TU_GROUP("phase order, 4 approaches: N E S W");
    const approach_t four[] = { APP_N, APP_E, APP_S, APP_W };
    check_order(4, four, 4);

    TU_GROUP("phase order, 3 approaches: N E S (W skipped)");
    const approach_t three[] = { APP_N, APP_E, APP_S };
    check_order(3, three, 3);
    /* W must never light at all */
    start_running();
    cmd(CMD_SET_APPROACHES, 3);
    for (uint32_t t = 0; t < 120000u; t += STEP) {
        TU_CHECK(out_now().veh[APP_W] == LIGHT_RED);
        fsm_tick(STEP);
    }

    TU_GROUP("phase order, 2 approaches: N E (S and W skipped)");
    const approach_t two[] = { APP_N, APP_E };
    check_order(2, two, 2);
    /* This is the case the car has to report honestly: South never goes
     * green, so there is no eta to give. */
    start_running();
    cmd(CMD_SET_APPROACHES, 2);
    for (uint32_t t = 0; t < 120000u; t += STEP) {
        TU_CHECK(out_now().veh[APP_S] == LIGHT_RED);
        TU_CHECK(out_now().veh[APP_W] == LIGHT_RED);
        fsm_tick(STEP);
    }
}

static void test_phase_durations(void)
{
    TU_GROUP("green 5 s, amber 3 s, all-red 2 s");
    start_running();

    TU_EQ(measure_phase(APP_N, LIGHT_GREEN, 60000u), 5000);
    TU_EQ(measure_phase(APP_N, LIGHT_AMBER, 60000u), 3000);

    /* After North's amber every vehicle lamp is red for 2 s. */
    uint32_t all_red = 0;
    while (all_red <= 60000u) {
        const fsm_out_t o = out_now();
        if (o.veh[APP_N] != LIGHT_RED || o.veh[APP_E] != LIGHT_RED ||
            o.veh[APP_S] != LIGHT_RED || o.veh[APP_W] != LIGHT_RED) {
            break;
        }
        fsm_tick(STEP);
        all_red += STEP;
    }
    TU_EQ(all_red, 2000);
    /* and East is the one that follows */
    TU_EQ(out_now().veh[APP_E], LIGHT_GREEN);

    TU_GROUP("full cycle lengths");
    /* 4 approaches x (5 + 3 + 2) = 40 s */
    start_running();
    TU_EQ(time_to_next(APP_N, LIGHT_GREEN, 120000u), 40000);

    /* 2 approaches x 10 s = 20 s */
    start_running();
    cmd(CMD_SET_APPROACHES, 2);
    TU_EQ(time_to_next(APP_N, LIGHT_GREEN, 120000u), 20000);
}

/* ------------------------------------------------------- only one green ---- */

static void test_never_two_greens(void)
{
    TU_GROUP("never two greens at once, and ped green excludes all vehicles");
    for (uint32_t n = 2; n <= 4; n++) {
        start_running();
        cmd(CMD_SET_APPROACHES, n);
        for (uint32_t t = 0; t < 200000u; t += STEP) {
            if (t == 7000u || t == 90000u) {
                fsm_request_crossing();
            }
            const fsm_out_t o = out_now();

            int greens = 0, ambers = 0;
            for (int a = 0; a < APP_COUNT; a++) {
                if (o.veh[a] == LIGHT_GREEN) { greens++; }
                if (o.veh[a] == LIGHT_AMBER) { ambers++; }
            }
            TU_CHECK(greens <= 1);
            TU_CHECK(ambers <= 1);
            TU_CHECK(greens + ambers <= 1);

            /* While people are crossing, nothing may be green or amber. */
            if (o.ped == LIGHT_GREEN) {
                TU_CHECK(greens == 0 && ambers == 0);
            }
            fsm_tick(STEP);
        }
    }
}

/* ------------------------------------------------------- the crossing ------ */

static void test_crossing(void)
{
    TU_GROUP("crossing runs after the current amber and all-red");
    start_running();

    /* Press 2 s into North's green. */
    step_ms(2000);
    fsm_request_crossing();
    TU_CHECK(out_now().ped_waiting);
    /* It must not interrupt the green it was pressed during. */
    TU_EQ(out_now().veh[APP_N], LIGHT_GREEN);
    TU_EQ(out_now().ped, LIGHT_RED);

    /* 3 s left of green, then 3 s amber, then 2 s all-red -> ped green. */
    step_ms(3000);
    TU_EQ(out_now().veh[APP_N], LIGHT_AMBER);
    step_ms(3000);
    TU_EQ(out_now().ped, LIGHT_RED);          /* all-red first */
    step_ms(2000);
    TU_EQ(out_now().ped, LIGHT_GREEN);        /* now they cross */
    TU_CHECK(!out_now().ped_waiting);         /* latch consumed */

    TU_GROUP("ped green 6 s, then 2 s all-red, then the next approach");
    /* Vehicles stay red throughout. Asserted directly rather than with
     * measure_phase(), which advances time and was stealing a tick from the
     * ped-green measurement below. */
    for (int a = 0; a < APP_COUNT; a++) {
        TU_EQ(out_now().veh[a], LIGHT_RED);
    }
    uint32_t ped = 0;
    while (ped <= 20000u && out_now().ped == LIGHT_GREEN) {
        fsm_tick(STEP);
        ped += STEP;
    }
    TU_EQ(ped, 6000);
    /* 2 s all-red after the crossing, then East (the approach after North) */
    step_ms(2000);
    TU_EQ(out_now().veh[APP_E], LIGHT_GREEN);

    TU_GROUP("ten presses during one green give exactly one crossing");
    /* This is the rule from section 5: extra presses in the same cycle are
     * ignored. Press ten times, then stop pressing, and exactly one crossing
     * must follow -- not ten queued ones. */
    start_running();
    step_ms(1000);
    for (int i = 0; i < 10; i++) {
        fsm_request_crossing();
    }
    int crossings = 0;
    light_t prev = out_now().ped;
    for (uint32_t t = 0; t < 120000u; t += STEP) {
        const light_t p = out_now().ped;
        if (p == LIGHT_GREEN && prev != LIGHT_GREEN) { crossings++; }
        prev = p;
        fsm_tick(STEP);
    }
    TU_EQ(crossings, 1);

    TU_GROUP("holding the button never crosses twice in a row");
    /*
     * Continuous demand SHOULD be served repeatedly -- that is what a
     * demand-actuated crossing does, and each press after a crossing finishes
     * is a new pedestrian. What must never happen is two crossings
     * back-to-back with no vehicle green in between, which would strand
     * traffic completely.
     */
    start_running();
    bool seen_vehicle_green = true;   /* we start in North green */
    int  back_to_back = 0;
    prev = out_now().ped;
    for (uint32_t t = 0; t < 200000u; t += STEP) {
        fsm_request_crossing();       /* held down the whole time */
        const fsm_out_t o = out_now();

        if (o.state == FSM_GREEN) { seen_vehicle_green = true; }
        if (o.ped == LIGHT_GREEN && prev != LIGHT_GREEN) {
            if (!seen_vehicle_green) { back_to_back++; }
            seen_vehicle_green = false;
        }
        prev = o.ped;
        fsm_tick(STEP);
    }
    TU_EQ(back_to_back, 0);

    TU_GROUP("a press while stopped is ignored");
    fsm_init();
    fsm_request_crossing();
    TU_CHECK(!out_now().ped_waiting);
    TU_EQ(out_now().ped, LIGHT_RED);

    TU_GROUP("ped red whenever the crossing is not running");
    start_running();
    for (uint32_t t = 0; t < 80000u; t += STEP) {
        const fsm_out_t o = out_now();
        if (o.state != FSM_PED_GREEN) {
            TU_CHECK(o.ped == LIGHT_RED);
        }
        fsm_tick(STEP);
    }
}

/* ------------------------------------------------------- stop and start ---- */

static void test_stop_start(void)
{
    TU_GROUP("stop holds every lamp red");
    start_running();
    step_ms(2000);
    cmd(CMD_STOP, 0);

    for (uint32_t t = 0; t < 30000u; t += STEP) {
        const fsm_out_t o = out_now();
        for (int a = 0; a < APP_COUNT; a++) {
            TU_CHECK(o.veh[a] == LIGHT_RED);
        }
        TU_CHECK(o.ped == LIGHT_RED);
        TU_CHECK(!o.running);
        fsm_tick(STEP);
    }

    TU_GROUP("start always restarts at North green");
    cmd(CMD_START, 0);
    TU_EQ(out_now().veh[APP_N], LIGHT_GREEN);
    TU_EQ(out_now().approach, APP_N);
    TU_CHECK(out_now().running);

    /* Even from mid-rotation. */
    step_ms(25000);
    TU_CHECK(out_now().approach != APP_N);
    cmd(CMD_START, 0);
    TU_EQ(out_now().approach, APP_N);
    TU_EQ(out_now().veh[APP_N], LIGHT_GREEN);

    TU_GROUP("stop clears a pending crossing");
    start_running();
    fsm_request_crossing();
    TU_CHECK(out_now().ped_waiting);
    cmd(CMD_STOP, 0);
    TU_CHECK(!out_now().ped_waiting);
    cmd(CMD_START, 0);
    TU_CHECK(!out_now().ped_waiting);
}

/* ------------------------------------------------- set_timing and rush ----- */

static void test_set_timing(void)
{
    TU_GROUP("set_timing bounds: 2-30 s accepted, outside rejected");
    fsm_init();
    TU_EQ(cmd_timing(APP_S, 2000),  FSM_OK);
    TU_EQ(cmd_timing(APP_S, 30000), FSM_OK);
    TU_EQ(cmd_timing(APP_S, 15000), FSM_OK);
    TU_EQ(cmd_timing(APP_S, 1999),  FSM_ERR_RANGE);
    TU_EQ(cmd_timing(APP_S, 30001), FSM_ERR_RANGE);
    TU_EQ(cmd_timing(APP_S, 0),     FSM_ERR_RANGE);
    TU_EQ(cmd_timing(APP_S, 60000), FSM_ERR_RANGE);
    TU_EQ(cmd_timing((approach_t)APP_COUNT, 5000), FSM_ERR_RANGE);

    TU_GROUP("a rejected set_timing changes nothing");
    start_running();
    TU_EQ(cmd_timing(APP_N, 99999), FSM_ERR_RANGE);
    TU_EQ(out_now().green_ms[APP_N], 5000);
    TU_EQ(measure_phase(APP_N, LIGHT_GREEN, 60000u), 5000);

    TU_GROUP("set_timing takes effect at that approach's NEXT green");
    start_running();
    step_ms(1000);                            /* 1 s into North's green */
    TU_EQ(cmd_timing(APP_N, 12000), FSM_OK);
    TU_EQ(out_now().green_ms[APP_N], 12000);  /* reported immediately */
    /* but the green in progress is NOT extended: 4 s of the original 5 left */
    TU_EQ(measure_phase(APP_N, LIGHT_GREEN, 60000u), 4000);
    /* the next North green is the new length */
    advance_until(APP_N, LIGHT_GREEN, 120000u);
    TU_EQ(measure_phase(APP_N, LIGHT_GREEN, 60000u), 12000);

    TU_GROUP("set_timing on another approach does not disturb this one");
    start_running();
    TU_EQ(cmd_timing(APP_S, 20000), FSM_OK);
    TU_EQ(measure_phase(APP_N, LIGHT_GREEN, 60000u), 5000);
    advance_until(APP_S, LIGHT_GREEN, 120000u);
    TU_EQ(measure_phase(APP_S, LIGHT_GREEN, 60000u), 20000);
}

static void test_rush_mode(void)
{
    TU_GROUP("rush mode: North 10 s, others unchanged");
    start_running();
    TU_EQ(out_now().rush, false);
    cmd(CMD_MODE, 1);
    TU_CHECK(out_now().rush);

    /* Like set_timing, it applies from the next green, not to the one
     * already showing. */
    TU_EQ(measure_phase(APP_N, LIGHT_GREEN, 60000u), 5000);

    advance_until(APP_N, LIGHT_GREEN, 120000u);
    TU_EQ(measure_phase(APP_N, LIGHT_GREEN, 60000u), 10000);
    TU_EQ(measure_phase(APP_N, LIGHT_AMBER, 60000u), 3000);

    advance_until(APP_E, LIGHT_GREEN, 120000u);
    TU_EQ(measure_phase(APP_E, LIGHT_GREEN, 60000u), 5000);
    advance_until(APP_S, LIGHT_GREEN, 120000u);
    TU_EQ(measure_phase(APP_S, LIGHT_GREEN, 60000u), 5000);

    TU_GROUP("mode normal restores North");
    cmd(CMD_MODE, 0);
    TU_CHECK(!out_now().rush);
    advance_until(APP_N, LIGHT_GREEN, 120000u);
    TU_EQ(measure_phase(APP_N, LIGHT_GREEN, 60000u), 5000);

    TU_GROUP("rush mode does not override an explicit set_timing on others");
    start_running();
    cmd(CMD_MODE, 1);
    TU_EQ(cmd_timing(APP_E, 8000), FSM_OK);
    advance_until(APP_E, LIGHT_GREEN, 120000u);
    TU_EQ(measure_phase(APP_E, LIGHT_GREEN, 60000u), 8000);

    TU_GROUP("command range checks");
    fsm_init();
    cmd_msg_t c = { .type = CMD_MODE, .value = 2 };
    TU_EQ(fsm_command(&c), FSM_ERR_RANGE);
    c.type = CMD_SET_APPROACHES; c.value = 1;
    TU_EQ(fsm_command(&c), FSM_ERR_RANGE);
    c.value = 5;
    TU_EQ(fsm_command(&c), FSM_ERR_RANGE);
    c.value = 2;
    TU_EQ(fsm_command(&c), FSM_OK);
    c.type = CMD_BROADCAST; c.value = 2;
    TU_EQ(fsm_command(&c), FSM_ERR_RANGE);
    c.type = CMD_LOAD; c.value = 7;
    TU_EQ(fsm_command(&c), FSM_ERR_RANGE);
    /* commands the FSM does not own */
    c.type = CMD_STATS; c.value = 0;
    TU_EQ(fsm_command(&c), FSM_ERR_UNKNOWN);
    c.type = CMD_LAMP_TEST;
    TU_EQ(fsm_command(&c), FSM_ERR_UNKNOWN);
}

static void test_broadcast_load_flags(void)
{
    TU_GROUP("broadcast and load flags round-trip into the state message");
    fsm_init();
    TU_CHECK(out_now().broadcast);        /* on by default */
    TU_CHECK(!out_now().load);
    cmd(CMD_BROADCAST, 0);
    TU_CHECK(!out_now().broadcast);
    cmd(CMD_BROADCAST, 1);
    TU_CHECK(out_now().broadcast);
    cmd(CMD_LOAD, 1);
    TU_CHECK(out_now().load);
    cmd(CMD_LOAD, 0);
    TU_CHECK(!out_now().load);
}

/* ------------------------------------------------- green_in_ms (broadcast) - */

/*
 * Property test: whenever fsm_green_in_ms() says an approach goes green in
 * V ms, it must actually go green exactly V ms later.
 *
 * This is the payload of the ESP-NOW broadcast, so an error here makes the
 * car count down to the wrong moment in connected mode -- and it would be
 * invisible on the bench, because the number would still look plausible.
 *
 * Only predictions made after the last external event are checked: a
 * prediction cannot be expected to account for a button press that has not
 * happened yet.
 */
#define GTICKS 12000                        /* 120 s */
static int32_t       g_pred[GTICKS][APP_COUNT];
static unsigned char g_start[GTICKS][APP_COUNT];
static unsigned char g_on[GTICKS][APP_COUNT];

static void green_in_ms_scenario(const char *name, int mutate_tick,
                                 void (*mutate)(void))
{
    TU_GROUP(name);
    start_running();

    int prev_state = -1, prev_app = -1;
    for (int t = 0; t < GTICKS; t++) {
        if (mutate && t == mutate_tick) {
            mutate();
        }
        const fsm_out_t o = out_now();
        for (int a = 0; a < APP_COUNT; a++) {
            g_start[t][a] = 0;
            g_on[t][a]    = 0;
        }
        if (o.state == FSM_GREEN) {
            g_on[t][o.approach] = 1;
            if (!(prev_state == FSM_GREEN && prev_app == (int)o.approach)) {
                g_start[t][o.approach] = 1;
            }
        }
        prev_state = (int)o.state;
        prev_app   = (int)o.approach;

        fsm_green_in_ms(g_pred[t]);
        fsm_tick(STEP);
    }

    const int from = mutate ? mutate_tick : 0;
    for (int t = from; t < GTICKS; t++) {
        for (int a = 0; a < APP_COUNT; a++) {
            const int32_t v = g_pred[t][a];
            if (v < 0) {
                continue;                   /* unknown or inactive */
            }
            if (v == 0) {
                /* 0 must mean green RIGHT NOW, not a whole lap away. */
                TU_CHECK(g_on[t][a]);
                continue;
            }
            int found = -1;
            for (int u = t + 1; u < GTICKS; u++) {
                if (g_start[u][a]) { found = u; break; }
            }
            if (found < 0) {
                continue;                   /* past the end of the window */
            }
            TU_EQ(v, (long)(found - t) * (long)STEP);
        }
    }
}

static void m_cross(void)  { fsm_request_crossing(); }
static void m_timing(void) { cmd_timing(APP_S, 12000); }
static void m_rush(void)   { cmd(CMD_MODE, 1); }
static void m_three(void)  { cmd(CMD_SET_APPROACHES, 3); }

static void test_green_in_ms(void)
{
    green_in_ms_scenario("green_in_ms: steady 4-approach",  0,   NULL);
    green_in_ms_scenario("green_in_ms: crossing latched",   700, m_cross);
    green_in_ms_scenario("green_in_ms: S green -> 12 s",    2000, m_timing);
    green_in_ms_scenario("green_in_ms: rush mode",          3000, m_rush);
    green_in_ms_scenario("green_in_ms: 3 approaches",       1500, m_three);

    TU_GROUP("green_in_ms: -1 while stopped");
    start_running();
    step_ms(3000);
    cmd(CMD_STOP, 0);
    int32_t g[APP_COUNT];
    fsm_green_in_ms(g);
    for (int a = 0; a < APP_COUNT; a++) {
        TU_EQ(g[a], -1);
    }

    TU_GROUP("green_in_ms: -1 for approaches never served");
    start_running();
    cmd(CMD_SET_APPROACHES, 2);
    for (uint32_t t = 0; t < 60000u; t += STEP) {
        fsm_green_in_ms(g);
        TU_EQ(g[APP_S], -1);
        TU_EQ(g[APP_W], -1);
        TU_CHECK(g[APP_N] >= 0);
        TU_CHECK(g[APP_E] >= 0);
        fsm_tick(STEP);
    }
}

/* -------------------------------------------------------------------- main  */

int main(void)
{
    printf("test_lights_fsm\n");

    test_phase_order();
    test_phase_durations();
    test_never_two_greens();
    test_crossing();
    test_stop_start();
    test_set_timing();
    test_rush_mode();
    test_broadcast_load_flags();
    test_green_in_ms();

    return tu_report("test_lights_fsm");
}
