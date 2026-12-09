/*
 * test_timing.c -- host tests for the control-loop instrumentation.
 *
 * This module IS the project's timing evidence (docs/DESIGN.md section 10),
 * so it is worth testing properly: if the miss counter is wrong, the claim we
 * make in the interview is wrong.
 *
 * The clock is driven by the test, which is the whole reason timing.c takes
 * its bucket bounds and its deadline as parameters instead of reading a
 * config.h.
 *
 * Several assertions here come straight off the hardware: the 11003/8997 pair
 * in test_one_slip() is a real reading from the junction board.
 */

#include <stdio.h>

#include "test_util.h"
#include "timing.h"

/* ------------------------------------------------------------- fake clock  */

static int64_t now_us;
static int64_t next_begin_us;

int64_t esp_timer_get_time(void) { return now_us; }

/* The eight histogram buckets the boards use, from their config.h. */
static const uint32_t BUCKETS[7] =
    { 9000u, 9900u, 10000u, 10100u, 10500u, 11000u, 20000u };
#define MISS_US 11000u

/*
 * One loop iteration. The period is measured begin-to-begin, so the previous
 * iteration's execution time must NOT be added on top of it. Getting that
 * wrong was a bug in the first version of this harness, not in timing.c.
 */
static void tick(uint32_t period_us, uint32_t exec_us)
{
    next_begin_us += period_us;
    now_us = next_begin_us;
    timing_tick_begin();
    now_us += exec_us;
    timing_tick_end();
}

/* Time passing with the loop not running at all: a blocking diagnostic. */
static void gap(int64_t us) { next_begin_us += us; }

static void fresh(void)
{
    now_us = 0;
    next_begin_us = 0;
    timing_init(BUCKETS, MISS_US);
}

static timing_stats_t snap(void)
{
    timing_stats_t s;
    timing_get(&s);
    return s;
}

/* ------------------------------------------------------------------ tests  */

static void test_clean_running(void)
{
    TU_GROUP("a clean 10 ms loop");
    fresh();
    for (int i = 0; i < 50; i++) {
        tick(10000, 40);
    }
    const timing_stats_t s = snap();
    TU_EQ(s.min_us, 10000);
    TU_EQ(s.avg_us, 10000);
    TU_EQ(s.max_us, 10000);
    TU_EQ(s.exec_max_us, 40);
    TU_EQ(s.misses, 0);
    TU_EQ(s.drops, 0);

    TU_GROUP("the first tick has no period to measure");
    fresh();
    tick(10000, 40);
    TU_EQ(snap().max_us, 0);          /* nothing recorded yet */
    tick(10000, 40);
    TU_EQ(snap().max_us, 10000);      /* now there is one */
}

static void test_miss_threshold(void)
{
    TU_GROUP("a miss is a period LONGER than 11 ms, not 11 ms exactly");
    /* DESIGN.md section 10 says "> 11 ms". The code used >= until this test
     * was written, which counted a period of exactly 11000 us -- the last
     * acceptable one -- as a failure. */
    fresh();
    tick(10000, 40);
    tick(10999, 40);
    TU_EQ(snap().misses, 0);
    tick(11000, 40);
    TU_EQ(snap().misses, 0);
    tick(11001, 40);
    TU_EQ(snap().misses, 1);
    tick(25000, 40);
    TU_EQ(snap().misses, 2);
}

static void test_one_slip(void)
{
    TU_GROUP("one late tick counts once, and min/max see both halves");
    /*
     * Real numbers off the junction board: max 11003, min 8997. They sum to
     * exactly 20000, which is the signature of a SINGLE slip -- the task woke
     * about 1 ms late and xTaskDelayUntil() recovered the grid on the next
     * tick, making that period correspondingly short. It is one event, not
     * two, and it is evidence the delay-until is working rather than drifting.
     */
    fresh();
    for (int i = 0; i < 10; i++) {
        tick(10000, 40);
    }
    tick(11003, 40);
    tick(8997, 40);
    const timing_stats_t s = snap();
    TU_EQ(s.misses, 1);
    TU_EQ(s.max_us, 11003);
    TU_EQ(s.min_us, 8997);
    TU_EQ(s.avg_us, 10000);           /* the pair averages out */
}

static void test_histogram(void)
{
    TU_GROUP("histogram buckets");
    fresh();
    tick(10000, 40);                  /* baseline, not counted */
    tick(8500,  40);                  /* below 9000  -> bucket 0 */
    tick(9500,  40);                  /* below 9900  -> bucket 1 */
    tick(9950,  40);                  /* below 10000 -> bucket 2 */
    tick(10050, 40);                  /* below 10100 -> bucket 3 */
    tick(10200, 40);                  /* below 10500 -> bucket 4 */
    tick(10800, 40);                  /* below 11000 -> bucket 5 */
    tick(15000, 40);                  /* below 20000 -> bucket 6 */
    tick(30000, 40);                  /* 20000 and up -> bucket 7 */
    const timing_stats_t s = snap();
    for (int b = 0; b < 8; b++) {
        TU_EQ(s.hist[b], 1);
    }

    TU_GROUP("a normal loop lands in one bucket");
    fresh();
    for (int i = 0; i < 101; i++) {
        tick(9950, 40);
    }
    TU_EQ(snap().hist[2], 100);       /* 101 ticks = 100 periods */
    TU_EQ(snap().hist[0], 0);
    TU_EQ(snap().hist[7], 0);
}

static void test_exec_and_drops(void)
{
    TU_GROUP("execution time tracks the maximum");
    fresh();
    tick(10000, 40);
    tick(10000, 120);
    tick(10000, 35);
    TU_EQ(snap().exec_max_us, 120);

    TU_GROUP("drops are counted");
    fresh();
    TU_EQ(snap().drops, 0);
    timing_note_drop();
    timing_note_drop();
    TU_EQ(snap().drops, 2);
}

static void test_load_label(void)
{
    TU_GROUP("the load label is reported and survives a reset");
    /*
     * This caught a real bug. lamp_test used to clear the counters with
     * timing_init(), which also wiped the load flag -- so a capture taken
     * after a lamp test with the hog running claimed load:false. A timing
     * capture that does not say whether the hog was running proves nothing,
     * which is the entire point of the load test.
     */
    fresh();
    TU_CHECK(!snap().load);
    timing_set_load(true);
    TU_CHECK(snap().load);

    timing_request_reset();
    tick(10000, 40);
    TU_CHECK(snap().load);            /* must NOT be cleared by a reset */

    timing_set_load(false);
    TU_CHECK(!snap().load);
}

static void test_reset_after_diagnostic(void)
{
    TU_GROUP("a reset after a diagnostic discards the gap it caused");
    fresh();
    for (int i = 0; i < 20; i++) {
        tick(10000, 40);
    }
    tick(11500, 900);                 /* something nasty happened */
    TU_EQ(snap().misses, 1);
    TU_EQ(snap().exec_max_us, 900);

    /* lamp_test: about 4.8 s with the loop not running at all. */
    timing_request_reset();
    gap(4800000);
    tick(10000, 40);

    const timing_stats_t s = snap();
    TU_EQ(s.misses, 0);
    TU_EQ(s.max_us, 0);               /* the 4.8 s gap is NOT a period */
    TU_EQ(s.min_us, 0);
    TU_EQ(s.exec_max_us, 40);
    TU_EQ(s.drops, 0);
    TU_EQ(s.hist[7], 0);              /* nor a 30 ms outlier */

    TU_GROUP("and normal measurement resumes immediately");
    for (int i = 0; i < 20; i++) {
        tick(10000, 40);
    }
    const timing_stats_t t2 = snap();
    TU_EQ(t2.avg_us, 10000);
    TU_EQ(t2.min_us, 10000);
    TU_EQ(t2.max_us, 10000);
    TU_EQ(t2.misses, 0);

    TU_GROUP("a reset requested twice is harmless");
    timing_request_reset();
    timing_request_reset();
    tick(10000, 40);
    tick(10000, 40);
    TU_EQ(snap().max_us, 10000);
}

static void test_long_run_no_wrap(void)
{
    TU_GROUP("the average does not wrap over a long run");
    /* The sum is 64-bit on purpose: a 32-bit sum of 10000 us samples wraps in
     * about 12 hours, which is longer than a demo but not longer than a board
     * left running on the bench overnight. */
    fresh();
    for (int i = 0; i < 200000; i++) {
        tick(10000, 40);
    }
    const timing_stats_t s = snap();
    TU_EQ(s.avg_us, 10000);
    TU_EQ(s.misses, 0);
}

/* -------------------------------------------------------------------- main  */

int main(void)
{
    printf("test_timing\n");

    test_clean_running();
    test_miss_threshold();
    test_one_slip();
    test_histogram();
    test_exec_and_drops();
    test_load_label();
    test_reset_after_diagnostic();
    test_long_run_no_wrap();

    return tu_report("test_timing");
}
