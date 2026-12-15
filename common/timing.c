/*
 * timing.c -- control-loop timing instrumentation (docs/DESIGN.md section 10).
 *
 * This is the project's timing evidence. The team chose software timing logs
 * over a logic analyser, so these numbers are what gets shown in the
 * interview: period min/avg/max, an 8-bucket histogram of the period, a
 * deadline-miss counter, and the execution time of the loop body.
 *
 * Everything in the hot path (timing_tick_begin/end) is two esp_timer reads
 * and some integer arithmetic. No locking, no formatting, no logging: it runs
 * inside a 10 ms hard deadline and must not be the reason one is missed.
 *
 * Reading the counters from another task is done without a lock on purpose.
 * The timing fields are 32-bit aligned words written only by the control
 * loop, so the worst a concurrent read can do is mix two adjacent samples into
 * one reporting-only message. Taking a mutex here would mean the control loop
 * could be made to wait on the stats task, which is precisely the priority
 * inversion the whole design is arranged to avoid.
 *
 * The one exception is `drops`. timing_note_drop() is called by every task
 * that writes status_q with timeout 0 -- the control loop, but also predict
 * (car) and rtstats (both boards, core 0). So `drops` has several writers, and
 * `drops++` is a read-modify-write that two tasks can interleave, losing one
 * increment. We accept that rather than lock it: drops is a diagnostic count
 * that should be 0, an off-by-one in it changes no decision, and a lock would
 * reintroduce the wait we are avoiding. Every other field keeps exactly one
 * writer.
 */

#include "timing.h"

#include <string.h>

#include "esp_timer.h"

#define HIST_BUCKETS 8

static struct {
    uint32_t bucket_us[HIST_BUCKETS - 1];   /* ascending upper bounds */
    uint32_t miss_us;

    /* An explicit flag, not a last_begin_us of 0, for the same reason as in
     * the car's model: esp_timer_get_time() can legitimately be 0 on the very
     * first tick, and a sentinel that is also a legal value silently
     * discards a sample. */
    bool     have_prev;
    int64_t  last_begin_us;    /* start of the previous iteration */
    int64_t  this_begin_us;    /* start of this iteration         */

    /* Raised by timing_request_reset() from another task, actioned by the
     * loop itself so that this struct keeps exactly one writer. */
    volatile bool reset_pending;

    uint32_t min_us, max_us;
    uint64_t sum_us;           /* 64-bit: a 32-bit sum of 10 000 us samples
                                * would wrap in about 12 hours */
    uint32_t count;
    uint32_t exec_max_us;
    uint32_t misses;
    uint32_t drops;
    uint16_t hist[HIST_BUCKETS];
    bool     load;
} t;

/* Clear the measurements, keeping the configuration and the `load` label.
 * Only ever called from the measuring loop -- see timing_request_reset(). */
static void clear_counters(void)
{
    t.have_prev   = false;
    t.min_us      = UINT32_MAX;
    t.max_us      = 0;
    t.sum_us      = 0;
    t.count       = 0;
    t.exec_max_us = 0;
    t.misses      = 0;
    t.drops       = 0;
    memset(t.hist, 0, sizeof(t.hist));
}

void timing_init(const uint32_t bucket_us[HIST_BUCKETS - 1], uint32_t miss_us)
{
    memset(&t, 0, sizeof(t));
    memcpy(t.bucket_us, bucket_us, sizeof(t.bucket_us));
    t.miss_us = miss_us;
    clear_counters();
}

void timing_request_reset(void)
{
    t.reset_pending = true;
}

void timing_tick_begin(void)
{
    t.this_begin_us = esp_timer_get_time();

    /* Action a reset asked for by a diagnostic on another task. Done here,
     * before anything is recorded, so the sample that spans the diagnostic's
     * own disturbance is discarded rather than counted. */
    if (t.reset_pending) {
        t.reset_pending = false;
        clear_counters();
    }

    /* The first call after a reset has no previous iteration to measure
     * against. */
    if (t.have_prev) {
        const int64_t d = t.this_begin_us - t.last_begin_us;
        const uint32_t period = (d > 0 && d < UINT32_MAX) ? (uint32_t)d : 0;

        if (period > 0) {
            if (period < t.min_us) { t.min_us = period; }
            if (period > t.max_us) { t.max_us = period; }
            t.sum_us += period;
            t.count++;

            /* Strictly greater than: docs/DESIGN.md section 10 defines a
             * missed deadline as a period "> 11 ms", so a period of exactly
             * miss_us is the last acceptable one, not the first bad one. */
            if (period > t.miss_us) {
                t.misses++;
            }

            /* Linear scan of seven bounds: cheaper than it looks, and the
             * branch predictor sees the same bucket almost every time. */
            int b = HIST_BUCKETS - 1;
            for (int i = 0; i < HIST_BUCKETS - 1; i++) {
                if (period < t.bucket_us[i]) { b = i; break; }
            }
            if (t.hist[b] < UINT16_MAX) {
                t.hist[b]++;
            }
        }
    }
    t.last_begin_us = t.this_begin_us;
    t.have_prev     = true;
}

void timing_tick_end(void)
{
    const int64_t d = esp_timer_get_time() - t.this_begin_us;
    if (d > 0 && (uint32_t)d > t.exec_max_us) {
        t.exec_max_us = (uint32_t)d;
    }
}

void timing_get(timing_stats_t *out)
{
    memset(out, 0, sizeof(*out));

    out->min_us      = (t.min_us == UINT32_MAX) ? 0 : t.min_us;
    out->max_us      = t.max_us;
    out->avg_us      = (t.count > 0) ? (uint32_t)(t.sum_us / t.count) : 0;
    out->exec_max_us = t.exec_max_us;
    out->misses      = t.misses;
    out->drops       = t.drops;
    out->load        = t.load;
    memcpy(out->hist, t.hist, sizeof(out->hist));
}

void timing_set_load(bool on)
{
    t.load = on;
}

void timing_note_drop(void)
{
    t.drops++;
}
