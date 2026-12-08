/*
 * predict_model.c -- the GLOSA learning model (docs/DESIGN.md section 6).
 *
 * Pure logic. See predict_model.h for the idea; this file is the arithmetic.
 *
 * All of it is integer. There is no floating point anywhere in the model, so
 * it behaves identically on the host test build and on the ESP32, and the
 * numbers in a failing test are the numbers the board saw.
 */

#include "predict_model.h"

#include <string.h>

#include "config.h"

/* ------------------------------------------------------------------- state */

static struct {
    /* What the lamps are doing right now, as last reported by an edge. */
    bool red_on;
    bool green_on;
    bool seen_red_edge;     /* has the red sensor EVER changed? */

    /* An explicit flag rather than treating a timestamp of 0 as "never":
     * esp_timer_get_time() really can be 0 at the very first edge, and a
     * sentinel value that is also a legal value cost us a skipped first
     * cycle when the host harness fed the model an edge at t=0. */
    bool    have_green_on;
    int64_t last_green_on_us;
    int64_t last_green_off_us;

    uint32_t cycle_ms;      /* smoothed green-on to green-on interval */
    uint32_t green_ms;      /* smoothed green duration                */
    uint32_t dev_ms;        /* smoothed |observation - estimate|, our
                             * stand-in for the standard deviation    */
    uint16_t cycles;        /* full cycles observed                   */

    /* How many intervals in a row have looked like a whole multiple of the
     * estimate. See the missed-edge handling in on_green_on(). */
    uint8_t  suspect_multiple;
} m;

/* --------------------------------------------------------------- helpers   */

/* Exponentially weighted moving average, done in integers:
 *     new = old + (sample - old) * NUM / DEN
 * Written as a signed difference so it converges from either direction
 * without needing a branch. */
static uint32_t ewma(uint32_t old, uint32_t sample)
{
    const int64_t diff = (int64_t)sample - (int64_t)old;
    return (uint32_t)((int64_t)old +
                      (diff * CFG_CYCLE_EWMA_NUM) / CFG_CYCLE_EWMA_DEN);
}

static uint32_t abs_diff(uint32_t a, uint32_t b)
{
    return (a > b) ? (a - b) : (b - a);
}

static uint32_t us_to_ms(int64_t us)
{
    return (uint32_t)(us / 1000);
}

/* --------------------------------------------------------------- the model */

void model_reset(void)
{
    memset(&m, 0, sizeof(m));
}

bool model_ready(void)
{
    return (m.cycles >= CFG_CONF_MIN_CYCLES) && (m.cycle_ms > 0);
}

/*
 * A green-on edge is the one event everything hangs off, because the interval
 * between two of them is the cycle length by definition -- whatever the
 * junction does in between, however many phases it has, and whether or not a
 * pedestrian pressed the button.
 */
static void on_green_on(int64_t t_us)
{
    if (m.have_green_on) {
        const uint32_t observed = us_to_ms(t_us - m.last_green_on_us);

        /* Reject an implausibly short interval outright. A single flicker
         * that survived the 50 ms debounce, or a reflection off a passing
         * car, must not be mistaken for a complete cycle. */
        if (observed >= 1000u) {
            if (m.cycle_ms == 0) {
                /* First complete interval: seed rather than average, or we
                 * would spend several cycles climbing away from zero. */
                m.cycle_ms = observed;
                m.dev_ms   = 0;
                m.cycles   = 1;
            } else if (abs_diff(observed, m.cycle_ms) >
                       (m.cycle_ms * CFG_CYCLE_RESEED_PCT) / 100u) {
                /*
                 * More than 30% away from what we expected. Two completely
                 * different things look like this, and telling them apart is
                 * what keeps the countdown honest:
                 *
                 *  (a) WE MISSED A GREEN. A tube slipped, somebody leaned
                 *      over the sensor, a packet of edges was dropped. The
                 *      interval we just measured is then very close to TWO
                 *      (or three) whole cycles, because the junction carried
                 *      on exactly as before.
                 *
                 *  (b) THE JUNCTION'S TIMING CHANGED. Somebody sent
                 *      set_timing, or changed the number of active
                 *      approaches, and every interval from now on is the new
                 *      length.
                 *
                 * In case (a) re-seeding would be wrong: it would throw away
                 * a good estimate and double it. In case (b) keeping the old
                 * estimate would be wrong. They are indistinguishable from
                 * ONE interval -- going from 2 to 4 approaches doubles the
                 * cycle exactly, which is also what a single missed edge
                 * looks like.
                 *
                 * So we give the benefit of the doubt exactly once. The first
                 * interval that looks like a clean multiple is treated as a
                 * missed edge and the estimate is kept. If the NEXT interval
                 * looks the same way again, it was never a dropped edge: the
                 * junction really is running a different cycle, and we
                 * re-seed one cycle later.
                 */
                const uint32_t k = (observed + m.cycle_ms / 2u) / m.cycle_ms;
                const bool clean_multiple =
                    (k >= 2u) && (k <= 4u) &&
                    (abs_diff(observed, k * m.cycle_ms) <=
                     (m.cycle_ms * 15u) / 100u);

                if (clean_multiple && m.suspect_multiple == 0) {
                    /* Assume a missed edge. Keep the estimate and do not
                     * count a cycle we did not actually observe; the
                     * countdown re-anchors on this green either way, because
                     * last_green_on_us is updated below. */
                    m.suspect_multiple = 1;
                } else {
                    /* A real timing change (or the second multiple in a
                     * row). Re-seed, and say honestly that we have seen only
                     * one cycle of the new pattern -- which drops confidence
                     * to 0 until two more arrive. */
                    m.cycle_ms         = observed;
                    m.dev_ms           = 0;
                    m.cycles           = 1;
                    m.suspect_multiple = 0;
                }
            } else {
                m.dev_ms           = ewma(m.dev_ms, abs_diff(observed, m.cycle_ms));
                m.cycle_ms         = ewma(m.cycle_ms, observed);
                m.suspect_multiple = 0;
                if (m.cycles < UINT16_MAX) {
                    m.cycles++;
                }
            }
        }
    }
    m.last_green_on_us = t_us;
    m.have_green_on    = true;
}

void model_on_edge(light_t lamp, bool on, int64_t t_us)
{
    if (lamp == LIGHT_GREEN) {
        m.green_on = on;
        if (on) {
            on_green_on(t_us);
        } else {
            m.last_green_off_us = t_us;
            /* Measured green duration. Used so that the countdown stays
             * consistent while the light is actually green rather than
             * jumping when it ends. */
            if (m.have_green_on && t_us > m.last_green_on_us) {
                const uint32_t dur = us_to_ms(t_us - m.last_green_on_us);
                m.green_ms = (m.green_ms == 0) ? dur : ewma(m.green_ms, dur);
            }
        }
    } else if (lamp == LIGHT_RED) {
        m.red_on        = on;
        m.seen_red_edge = true;
    }
}

void model_query(int64_t now_us, model_out_t *out)
{
    memset(out, 0, sizeof(*out));
    out->cycles   = m.cycles;
    out->cycle_ms = m.cycle_ms;
    out->green_ms = m.green_ms;

    /*
     * What is the light doing? Taken from the sensors, not from the model, so
     * this stays right even before anything has been learned.
     *
     * Green lit                -> GREEN.
     * Red lit                  -> RED.
     * Neither                  -> AMBER. We never sense amber directly (there
     *                             are only two LDRs), but on the watched
     *                             approach the only time both the red and
     *                             green lamps are dark IS the amber phase, so
     *                             it comes out for free.
     *
     * If the red sensor has never produced an edge -- the one-sensor case in
     * section 6, e.g. its tube slipped -- then "neither lit" is
     * indistinguishable from "red, which I cannot see", and claiming AMBER
     * would be a guess. Report RED, which is the safe answer for a driver.
     */
    if (m.green_on) {
        out->light = LIGHT_GREEN;
    } else if (m.red_on || !m.seen_red_edge) {
        out->light = LIGHT_RED;
    } else {
        out->light = LIGHT_AMBER;
    }

    /* Green now: there is nothing to wait for. Reported as 0 rather than
     * unknown, and the indicator shows solid green. */
    if (out->light == LIGHT_GREEN) {
        out->eta_green_ms = 0;
        out->conf_pct     = model_confidence_pct();
        return;
    }

    /*
     * Not enough history. This covers three real situations that all have the
     * same honest answer:
     *   - we have just powered up,
     *   - the junction is stopped,
     *   - the watched approach never goes green at all, which happens
     *     whenever `set_approaches 2` leaves South out of the rotation.
     * In every one of them the right output is "I do not know", not a number.
     */
    if (!model_ready()) {
        out->eta_green_ms = -1;
        out->conf_pct     = 0;
        return;
    }

    /* Count forward from the last green-on: the next one is due a whole cycle
     * after it. */
    const int64_t elapsed_ms = (now_us - m.last_green_on_us) / 1000;
    int64_t       eta        = (int64_t)m.cycle_ms - elapsed_ms;

    /*
     * Clamp at 0 rather than going negative. A green that is overdue means
     * the junction is doing something we have not learned yet (a pedestrian
     * phase, a timing change), and "any moment now" is both the truthful
     * answer and the safe one.
     */
    if (eta < 0) {
        eta = 0;
    }

    /* If we are more than one whole cycle overdue the estimate has clearly
     * come unstuck -- most likely the lights were stopped. Say unknown
     * instead of pinning the countdown at zero for ever. */
    if (elapsed_ms > (int64_t)m.cycle_ms * 2) {
        out->eta_green_ms = -1;
        out->conf_pct     = 0;
        return;
    }

    out->eta_green_ms = (int32_t)eta;
    out->conf_pct     = model_confidence_pct();
}

/*
 * Confidence, 0-100.
 *
 * Two independent things have to be true before a countdown is worth
 * believing, so they are multiplied rather than averaged -- either one being
 * bad has to be able to veto the result:
 *
 *   coverage: how many cycles we have seen, ramping from CFG_CONF_MIN_CYCLES
 *             (2, below which we report nothing at all) to
 *             CFG_CONF_FULL_CYCLES (6).
 *   stability: how consistent those cycles were. Expressed as the smoothed
 *             deviation measured against a quarter of the cycle length, so a
 *             junction that varies by a few hundred milliseconds still scores
 *             well while one that varies by seconds does not.
 */
uint8_t model_confidence_pct(void)
{
    if (!model_ready()) {
        return 0;
    }

    uint32_t coverage = ((uint32_t)m.cycles - CFG_CONF_MIN_CYCLES) * 100u /
                        (CFG_CONF_FULL_CYCLES - CFG_CONF_MIN_CYCLES);
    if (coverage > 100u) {
        coverage = 100u;
    }
    /* Never report 0 once we are ready, or "ready" and "no idea" would look
     * identical on the dashboard. */
    if (coverage < 10u) {
        coverage = 10u;
    }

    const uint32_t tolerance = m.cycle_ms / 4u;
    uint32_t stability = 100u;
    if (tolerance > 0 && m.dev_ms > 0) {
        if (m.dev_ms >= tolerance) {
            stability = 0u;
        } else {
            stability = 100u - (m.dev_ms * 100u / tolerance);
        }
    }

    return (uint8_t)((coverage * stability) / 100u);
}
