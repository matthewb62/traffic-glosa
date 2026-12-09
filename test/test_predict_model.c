/*
 * test_predict_model.c -- host tests for the car's learning model.
 *
 * Covers docs/DESIGN.md section 6. The model is pure C with no FreeRTOS, no
 * ADC and no clock of its own, which is what makes all of this testable: a
 * timing change mid-run, a dropped sensor reading, and a junction where the
 * watched approach never goes green are all things you cannot reliably
 * reproduce by standing in front of a traffic light.
 *
 * Several of these tests exist because they caught real bugs:
 *   - the first-cycle test caught a timestamp of 0 being used as the
 *     "no green seen yet" sentinel, which silently discarded one cycle;
 *   - the missed-edge test caught a dropped reading being treated as a timing
 *     change, which doubled the estimate.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "predict_model.h"
#include "test_util.h"

/* --------------------------------------------------------------- helpers   */

static void edge(light_t lamp, bool on, int64_t t_ms)
{
    model_on_edge(lamp, on, t_ms * 1000);
}

/* One South phase starting at t_ms: green on (red off), green off after
 * `green_ms`, red on 3 s later when the amber finishes. */
static void phase(int64_t t_ms, int64_t green_ms)
{
    edge(LIGHT_RED,   false, t_ms);
    edge(LIGHT_GREEN, true,  t_ms);
    edge(LIGHT_GREEN, false, t_ms + green_ms);
    edge(LIGHT_RED,   true,  t_ms + green_ms + 3000);
}

static model_out_t query_at(int64_t t_ms)
{
    model_out_t o;
    model_query(t_ms * 1000, &o);
    return o;
}

/* ------------------------------------------------- generated cycles ------- */

static void test_cycle_40s(void)
{
    TU_GROUP("40 s cycle: learns the length and counts down");
    model_reset();

    /* Nothing known before any green. */
    TU_EQ(query_at(0).eta_green_ms, -1);
    TU_EQ(query_at(0).conf_pct, 0);
    TU_CHECK(!model_ready());

    phase(0, 5000);
    /* One green seen is not a cycle: there is no interval yet. */
    TU_EQ(query_at(20000).eta_green_ms, -1);
    TU_CHECK(!model_ready());

    phase(40000, 5000);
    /* One interval -> the length is known but confidence needs two cycles. */
    TU_EQ(query_at(60000).cycle_ms, 40000);
    TU_EQ(query_at(60000).eta_green_ms, -1);

    phase(80000, 5000);
    TU_CHECK(model_ready());
    TU_EQ(query_at(100000).cycle_ms, 40000);
    TU_EQ(query_at(100000).eta_green_ms, 20000);   /* 20 s after the green */
    TU_EQ(query_at(115000).eta_green_ms, 5000);
    TU_EQ(query_at(119000).eta_green_ms, 1000);
    TU_CHECK(query_at(100000).conf_pct > 0);

    TU_GROUP("40 s cycle: confidence climbs with cycles seen");
    const uint8_t c3 = query_at(100000).conf_pct;
    phase(120000, 5000);
    const uint8_t c4 = query_at(140000).conf_pct;
    phase(160000, 5000);
    const uint8_t c5 = query_at(180000).conf_pct;
    TU_CHECK(c4 > c3);
    TU_CHECK(c5 > c4);
    TU_CHECK(c5 <= 100);
}

static void test_cycle_20s(void)
{
    TU_GROUP("20 s cycle (2 approaches active)");
    model_reset();
    for (int c = 0; c < 5; c++) {
        phase((int64_t)c * 20000, 5000);
    }
    TU_EQ(query_at(90000).cycle_ms, 20000);
    /* last green at 80 000, so 10 s in means 10 s to go */
    TU_EQ(query_at(90000).eta_green_ms, 10000);
    TU_CHECK(model_ready());
}

/* ------------------------------------------------- lamp colour ------------ */

static void test_light_colour(void)
{
    TU_GROUP("light: GREEN while green, RED while red, AMBER in between");
    model_reset();
    for (int c = 0; c < 4; c++) {
        phase((int64_t)c * 40000, 5000);
    }
    /* Replay one phase step by step, querying between the edges. */
    edge(LIGHT_RED, false, 160000);
    edge(LIGHT_GREEN, true, 160000);
    TU_EQ(query_at(162000).light, LIGHT_GREEN);
    TU_EQ(query_at(162000).eta_green_ms, 0);      /* green now = 0, not unknown */

    edge(LIGHT_GREEN, false, 165000);
    /* Both lamps dark: the only time that happens on this approach is amber,
     * so it comes out for free with no amber sensor. */
    TU_EQ(query_at(166000).light, LIGHT_AMBER);

    edge(LIGHT_RED, true, 168000);
    TU_EQ(query_at(170000).light, LIGHT_RED);
}

/* ------------------------------------------------- jitter ----------------- */

static void test_jitter(void)
{
    TU_GROUP("+/-200 ms jitter is smoothed, not treated as a change");
    model_reset();

    const int jit[] = { 0, 200, -150, 180, -200, 120, -90, 160, -170, 140 };
    int64_t t = 1000;                 /* deliberately not 0 */
    for (int c = 0; c < 10; c++) {
        phase(t, 5000);
        t += 40000 + jit[c];
    }

    const model_out_t o = query_at(t - 20000);
    /* The estimate must stay close to 40 s -- a re-seed would have left it
     * sitting on whichever jittered value arrived last. */
    TU_NEAR(o.cycle_ms, 40000, 300);
    /* And ten consistent cycles must leave it confident. */
    TU_CHECK(o.cycles >= 9);
    TU_CHECK(o.conf_pct >= 80);
}

/* ------------------------------------------------- timing change ---------- */

static void test_timing_change(void)
{
    TU_GROUP("timing change mid-run: re-adapts within two cycles");
    model_reset();

    for (int c = 0; c < 6; c++) {
        phase((int64_t)c * 40000, 5000);
    }
    TU_EQ(query_at(220000).cycle_ms, 40000);
    TU_CHECK(query_at(220000).conf_pct > 50);

    /* The junction drops to a 20 s cycle (someone sent set_approaches 2). */
    int64_t t = 240000;
    phase(t, 5000);                    /* this interval is still 40 s */
    t += 20000;
    phase(t, 5000);                    /* 20 s: more than 30% off -> re-seed */

    /* Re-seeded, so it honestly reports only one cycle of the new pattern
     * and refuses to give a number until it has two. */
    TU_EQ(query_at(t + 5000).cycle_ms, 20000);
    TU_EQ(query_at(t + 5000).eta_green_ms, -1);
    TU_EQ(query_at(t + 5000).conf_pct, 0);

    t += 20000;
    phase(t, 5000);                    /* second cycle of the new pattern */
    TU_EQ(query_at(t + 10000).cycle_ms, 20000);
    TU_EQ(query_at(t + 10000).eta_green_ms, 10000);
    TU_CHECK(model_ready());

    TU_GROUP("timing change the other way: 20 s -> 40 s");
    model_reset();
    for (int c = 0; c < 5; c++) {
        phase((int64_t)c * 20000, 5000);
    }
    TU_EQ(query_at(90000).cycle_ms, 20000);
    /* Doubling looks exactly like a missed edge, so the first one is absorbed
     * and the second settles it -- see test_missed_edge(). */
    int64_t u = 100000 + 40000;
    phase(u, 5000);
    u += 40000;
    phase(u, 5000);
    u += 40000;
    phase(u, 5000);
    TU_NEAR(query_at(u + 10000).cycle_ms, 40000, 1500);
}

/* ------------------------------------------------- missed edge ------------ */

static void test_missed_edge(void)
{
    TU_GROUP("a single missed green keeps the estimate");
    model_reset();
    for (int c = 0; c < 5; c++) {
        phase((int64_t)c * 20000, 5000);
    }
    TU_EQ(query_at(90000).cycle_ms, 20000);
    const uint16_t before = query_at(90000).cycles;

    /* The green at 100 000 is never seen -- a tube slipped, a hand over the
     * sensor -- so the next observed interval is 40 s, exactly double. */
    phase(120000, 5000);

    /* The estimate must NOT double. Before this was fixed, it re-seeded to
     * 40 000 and the countdown was wrong for minutes. */
    TU_EQ(query_at(130000).cycle_ms, 20000);
    /* and it must not count a cycle it did not actually observe */
    TU_EQ(query_at(130000).cycles, before);

    TU_GROUP("but a REAL doubling is accepted on the second interval");
    /* Same shape again: if 40 s really is the new cycle, the next interval is
     * also 40 s and the benefit of the doubt is withdrawn. */
    phase(160000, 5000);
    TU_EQ(query_at(170000).cycle_ms, 40000);
    TU_EQ(query_at(170000).cycles, 1);        /* one cycle of the new pattern */
    TU_EQ(query_at(170000).eta_green_ms, -1); /* honest about that */
}

/* ------------------------------------------------- degenerate cases ------- */

static void test_green_sensor_only(void)
{
    TU_GROUP("green sensor only: works with no red edges at all");
    model_reset();
    for (int c = 0; c < 5; c++) {
        const int64_t t = (int64_t)c * 20000;
        edge(LIGHT_GREEN, true,  t);
        edge(LIGHT_GREEN, false, t + 5000);
    }
    const model_out_t o = query_at(95000);
    TU_EQ(o.cycle_ms, 20000);
    TU_EQ(o.eta_green_ms, 5000);              /* 15 s after the 80 000 green */
    TU_CHECK(model_ready());
    /* With no red edge ever seen we cannot distinguish "red" from "amber", so
     * RED is reported -- the safe answer for a driver. */
    TU_EQ(o.light, LIGHT_RED);
}

static void test_never_green(void)
{
    TU_GROUP("watched approach never goes green: eta unknown, conf 0");
    model_reset();
    edge(LIGHT_RED, true, 0);
    for (int64_t t = 10000; t <= 300000; t += 10000) {
        const model_out_t o = query_at(t);
        TU_EQ(o.eta_green_ms, -1);            /* -> JSON null */
        TU_EQ(o.conf_pct, 0);
        TU_EQ(o.light, LIGHT_RED);
        TU_EQ(o.cycles, 0);
        TU_EQ(o.cycle_ms, 0);
    }
    TU_CHECK(!model_ready());
}

static void test_reset(void)
{
    TU_GROUP("reset clears everything learned");
    model_reset();
    for (int c = 0; c < 6; c++) {
        phase((int64_t)c * 40000, 5000);
    }
    TU_CHECK(model_ready());
    TU_CHECK(query_at(220000).cycles >= 4);

    model_reset();
    TU_CHECK(!model_ready());
    const model_out_t o = query_at(220000);
    TU_EQ(o.cycles, 0);
    TU_EQ(o.cycle_ms, 0);
    TU_EQ(o.eta_green_ms, -1);
    TU_EQ(o.conf_pct, 0);

    /* and it can learn again from scratch afterwards */
    for (int c = 0; c < 3; c++) {
        phase(300000 + (int64_t)c * 40000, 5000);
    }
    TU_CHECK(model_ready());
    TU_EQ(query_at(400000).cycle_ms, 40000);
}

static void test_stale_estimate(void)
{
    TU_GROUP("more than two cycles overdue: say unknown, not zero for ever");
    model_reset();
    for (int c = 0; c < 4; c++) {
        phase((int64_t)c * 40000, 5000);
    }
    /* The junction is stopped just after the last green at 120 000. */
    TU_EQ(query_at(150000).eta_green_ms, 10000);
    TU_EQ(query_at(165000).eta_green_ms, 0);    /* overdue: "any moment now" */
    TU_EQ(query_at(190000).eta_green_ms, 0);
    /* but not pinned at 0 for ever */
    TU_EQ(query_at(220000).eta_green_ms, -1);
    TU_EQ(query_at(220000).conf_pct, 0);
}

static void test_pedestrian_crossing(void)
{
    TU_GROUP("a pedestrian crossing stretches one cycle by 8 s");
    /*
     * The learned model cannot see a button press coming, so the countdown
     * reaches 0 and waits. This test pins down that known limitation so that
     * nobody "fixes" it by accident, and documents the behaviour we describe
     * in the interview: early, never a false green, and self-correcting.
     */
    model_reset();
    for (int c = 0; c < 6; c++) {
        phase((int64_t)c * 40000, 5000);
    }
    const int64_t g = 240000;
    phase(g, 5000);

    /* ped green 6 s + all-red 2 s = this cycle is 48 s, not 40 s */
    TU_EQ(query_at(g + 40000).eta_green_ms, 0);   /* 8 s early */
    TU_EQ(query_at(g + 47000).eta_green_ms, 0);
    /* It never claims the light is green -- that comes from the sensor. */
    TU_EQ(query_at(g + 47000).light, LIGHT_RED);

    /* 48 s is only 20% off, under the re-seed threshold, so it smooths. */
    phase(g + 48000, 5000);
    TU_NEAR(query_at(g + 58000).cycle_ms, 42000, 100);

    /* and decays back towards 40 s over the following normal cycles */
    int64_t t = g + 48000 + 40000;
    for (int c = 0; c < 6; c++) {
        phase(t, 5000);
        t += 40000;
    }
    TU_NEAR(query_at(t - 20000).cycle_ms, 40000, 600);
}

/* ------------------------------------------------- CSV fixture ------------ */

/*
 * Load a fake log in the format docs/DESIGN.md section 6 specifies:
 *   t_ms,lamp,state      e.g.  0,GREEN,ON
 * Blank lines and lines starting '#' are ignored.
 *
 * This matters beyond convenience: it means a capture taken off the real
 * hardware can be replayed through the model on a laptop, so a prediction
 * that misbehaved on the bench can be debugged without the bench.
 */
static int load_csv(const char *path)
{
    FILE *f = fopen(path, "r");
    if (f == NULL) {
        printf("    FAIL could not open %s\n", path);
        return -1;
    }

    char line[128];
    int  rows = 0;
    while (fgets(line, sizeof(line), f) != NULL) {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') {
            continue;
        }
        long t_ms = 0;
        char lamp[16] = { 0 };
        char state[16] = { 0 };
        if (sscanf(line, "%ld,%15[^,],%15s", &t_ms, lamp, state) != 3) {
            continue;
        }
        const light_t l  = (strcmp(lamp, "GREEN") == 0) ? LIGHT_GREEN : LIGHT_RED;
        const bool    on = (strncmp(state, "ON", 2) == 0);
        edge(l, on, t_ms);
        rows++;
    }
    fclose(f);
    return rows;
}

static void test_csv_fixture(void)
{
    TU_GROUP("replay the CSV fake-log fixture");
    model_reset();

    /* Run from test/ via the Makefile, so the path is relative to that. */
    const int rows = load_csv("fixtures/cycle_40s.csv");
    TU_EQ(rows, 16);
    if (rows <= 0) {
        return;
    }

    /* Four 40 s cycles, last green at 120 000. */
    TU_CHECK(model_ready());
    TU_EQ(query_at(140000).cycle_ms, 40000);
    TU_EQ(query_at(140000).eta_green_ms, 20000);
    TU_EQ(query_at(155000).eta_green_ms, 5000);
    TU_CHECK(query_at(140000).cycles >= 3);

    /*
     * `light` is the state the last edge left the lamps in -- red on, green
     * off, from the final rows of the file. model_query()'s timestamp drives
     * the countdown arithmetic only; it does not rewind the lamp state, so
     * passing an earlier time does not replay history. Worth being explicit
     * about, because it is an easy thing to assume.
     */
    TU_EQ(query_at(140000).light, LIGHT_RED);
    TU_EQ(query_at(122000).light, LIGHT_RED);
}

/* -------------------------------------------------------------------- main  */

int main(void)
{
    printf("test_predict_model\n");

    test_cycle_40s();
    test_cycle_20s();
    test_light_colour();
    test_jitter();
    test_timing_change();
    test_missed_edge();
    test_green_sensor_only();
    test_never_green();
    test_reset();
    test_stale_estimate();
    test_pedestrian_crossing();
    test_csv_fixture();

    return tu_report("test_predict_model");
}
