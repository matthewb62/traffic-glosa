/*
 * timing.h -- instrumentation for a periodic hard real-time loop.
 *
 * Shared by both boards: the junction's 10 ms light-control loop and the car's
 * 10 ms sensor loop are measured with identical code, so the `stats` message
 * means the same thing on both and one dashboard panel serves both.
 *
 * The loop calls timing_tick_begin()/timing_tick_end() around its work. Those
 * do nothing but read esp_timer and bump integer counters: no formatting, no
 * logging, no locking, because they sit inside the timed path. The numbers are
 * read out and turned into JSON by the priority-2 stats task.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "protocol.h"

/* Bucket bounds and the deadline come from each board's config.h, so this
 * shared module holds no timing constants of its own.
 *   bucket_us: 7 ascending upper bounds -> 8 histogram buckets.
 *   miss_us:   a period at or above this counts as a missed deadline. */
void timing_init(const uint32_t bucket_us[7], uint32_t miss_us);

/* Call at the top of every loop iteration, immediately after the delay.
 * Records the period since the previous call. */
void timing_tick_begin(void);

/* Call at the end of the iteration's work. Records execution time. */
void timing_tick_end(void);

/* Snapshot the counters. Safe to call from another task: the fields are
 * 32-bit and written only by the control loop, so a torn read can at worst
 * mix two adjacent samples in a reporting-only message. */
void timing_get(timing_stats_t *out);

/* Reflected in the `stats` message so a timing capture can be labelled with
 * whether the load hog was running when it was taken. */
void timing_set_load(bool on);

/* Record a status_q drop (counted here so it rides along in `stats`).
 * Called from several tasks, unlike everything else here; see timing.c for
 * why an unlocked increment is acceptable for this one counter. */
void timing_note_drop(void);

/*
 * Ask for the counters to be cleared. Safe to call from ANY task.
 *
 * It only raises a flag; the periodic loop performs the clear itself at the
 * top of its next iteration. That is deliberate. The whole reason this module
 * needs no lock is that exactly one task writes these fields, and a
 * diagnostic clearing them from another task would throw that invariant away
 * for no good reason.
 *
 * Call this after anything that disturbs the loop -- a lamp test, a pin dump
 * -- so the timing evidence we capture for the slides describes normal
 * running and nothing else. The `load` label and the bucket configuration
 * deliberately SURVIVE a reset: they describe how the measurement is set up,
 * not what was measured.
 */
void timing_request_reset(void);
