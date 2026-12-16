/*
 * sensor.c -- the car's LDR sampling task: priority 10, core 1, every 10 ms.
 *
 * Reads both GL5528 dividers on ADC1, decides whether each lamp is lit, and
 * pushes one light_event_t per confirmed edge onto event_q.
 *
 * Why priority 10, the same as the junction's control loop: this is the
 * board's real-time data acquisition (spec requirement 4). A late sample is a
 * lost edge, and a lost edge corrupts the learned cycle length -- which is
 * the one thing the whole car exists to compute. Nothing else on this board
 * matters more, so it outranks everything, and it is pinned to core 1 away
 * from the WiFi stack.
 *
 * THE SELF-CALIBRATION, which is the interesting part:
 *
 * We cannot hard-code a threshold. The reading depends on the room lights,
 * how well the tube seats over the LED, the LED's brightness and the
 * particular LDR, all of which change between the bench and the demo table.
 * So each channel tracks its own running minimum and maximum, puts the
 * threshold at the midpoint of that span, and applies hysteresis either side.
 * A channel whose span is too narrow to be meaningful is reported as "off"
 * rather than guessed at.
 */

#include "sensor.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "config.h"
#include "pins.h"
#include "timing.h"

static const char *TAG = "sensor";

/* The two channels, in the order they appear in the `raw` array of a `pred`
 * message: [0] = red lamp sensor, [1] = green lamp sensor. */
enum { CH_RED = 0, CH_GREEN = 1, CH_COUNT = 2 };

static const adc_channel_t ADC_CH[CH_COUNT] = {
    [CH_RED]   = ADC_CH_LDR_RED,
    [CH_GREEN] = ADC_CH_LDR_GREEN,
};

static const light_t CH_LAMP[CH_COUNT] = {
    [CH_RED]   = LIGHT_RED,
    [CH_GREEN] = LIGHT_GREEN,
};

/* -------------------------------------------------------- per-channel state */

typedef struct {
    uint16_t raw;            /* median of the last three ADC reads         */
    uint16_t recent[3];      /* those three reads, oldest overwritten      */
    uint8_t  recent_next;    /* index in recent[] the next read goes to    */
    uint16_t lo, hi;         /* tracked span of this channel               */
    bool     span_valid;     /* lo/hi have been seeded                     */

    bool     level;          /* debounced, published level (lit or not)    */
    bool     candidate;      /* level we are currently waiting to confirm  */
    uint32_t stable_ms;      /* how long `candidate` has held              */
} chan_t;

static chan_t s_chan[CH_COUNT];

static adc_oneshot_unit_handle_t s_adc;
static QueueHandle_t             s_event_q;

/* ---------------------------------------------------------------- readout  */

void sensor_get_raw(uint16_t out[2])
{
    /* Two 16-bit reads of values written only by this task. Worst case the
     * caller sees one sample old, which is meaningless for a display field,
     * and it costs the sampling loop nothing. */
    out[0] = s_chan[CH_RED].raw;
    out[1] = s_chan[CH_GREEN].raw;
}

void sensor_get_thresholds(uint16_t out[2])
{
    for (int i = 0; i < CH_COUNT; i++) {
        const chan_t *c = &s_chan[i];
        out[i] = c->span_valid ? (uint16_t)(((uint32_t)c->lo + c->hi) / 2u) : 0u;
    }
}

/* -------------------------------------------------------------- filtering  */

/*
 * Median of three. One sample that is wildly wrong -- on the bench a loose
 * jumper made the red LDR read a full-scale 4095 for single samples -- can
 * never be the median of three, so it never reaches track_span(). That
 * matters more than it looks: without this, one spike sets the tracked `hi`
 * to 4095, the midpoint threshold jumps far above the real lamp, and the
 * channel reads "dark" for minutes while the span decays back at 2 counts/s.
 * A real lamp change survives the filter, just one 10 ms sample later.
 */
static uint16_t median3(uint16_t a, uint16_t b, uint16_t c)
{
    if (a > b) { const uint16_t t = a; a = b; b = t; }
    if (b > c) { b = c; }
    return (a > b) ? a : b;
}

/* ------------------------------------------------------------ calibration  */

/*
 * Fold a new reading into the channel's tracked span.
 *
 * The span also DECAYS slowly back towards the current reading. Without that,
 * one stray bright reading -- a phone torch, somebody's hand, a camera flash
 * during the demo -- would widen `hi` permanently and drag the threshold up
 * with it for the rest of the session. CFG_LDR_DECAY_PER_SEC is deliberately
 * tiny (2 counts/s) so a genuine lamp, which reappears every cycle, always
 * re-establishes the span faster than it decays.
 */
static void track_span(chan_t *c, uint16_t raw, uint32_t dt_ms)
{
    if (!c->span_valid) {
        c->lo = raw;
        c->hi = raw;
        c->span_valid = true;
        return;
    }

    if (raw < c->lo) { c->lo = raw; }
    if (raw > c->hi) { c->hi = raw; }

    const uint32_t decay = (CFG_LDR_DECAY_PER_SEC * dt_ms) / 1000u;
    if (decay > 0 && c->hi > c->lo) {
        /* Pull both ends in, but never past the current reading, or the span
         * would collapse through it and invert. */
        if (c->hi > raw) {
            c->hi = (uint16_t)((c->hi - decay > raw) ? (c->hi - decay) : raw);
        }
        if (c->lo < raw) {
            c->lo = (uint16_t)((c->lo + decay < raw) ? (c->lo + decay) : raw);
        }
    }
}

/*
 * Is this channel's lamp lit?
 *
 * Threshold at the midpoint of the span, with a hysteresis band of
 * CFG_LDR_HYSTERESIS_PCT of the span either side: to turn ON the reading must
 * clear the upper edge of the band, to turn OFF it must fall below the lower
 * edge. A single threshold would chatter whenever a reading sat on it, which
 * on a slowly-fading LDR is most of the transition.
 */
static bool decide_lit(const chan_t *c)
{
    if (!c->span_valid) {
        return false;
    }

    const uint32_t span = (uint32_t)c->hi - c->lo;

    /* Too little contrast to mean anything: a sensor covered up, unplugged,
     * or watching a lamp that never lights. Reporting "not lit" is the
     * honest answer, and it is what lets the model recognise the
     * one-sensor and never-green cases instead of inventing edges. */
    if (span < CFG_LDR_MIN_SPAN) {
        return false;
    }

    const uint32_t mid  = ((uint32_t)c->lo + c->hi) / 2u;
    const uint32_t band = (span * CFG_LDR_HYSTERESIS_PCT) / 100u;

    if (c->level) {
        /* Currently lit: stay lit until we drop clearly below. */
        return c->raw > (mid - band);
    }
    /* Currently dark: do not light up until we rise clearly above. */
    return c->raw > (mid + band);
}

/* ---------------------------------------------------------------- the task */

static void sensor_task(void *arg)
{
    (void)arg;

    const uint32_t buckets[7] = CFG_TIMING_BUCKETS_US;
    timing_init(buckets, CFG_DEADLINE_MISS_US);

    TickType_t last_wake   = xTaskGetTickCount();
    bool       probe_level = false;

    for (;;) {
        /* Same reasoning as the junction's control loop: the next wake-up is
         * computed from the last one, so the sample rate does not drift with
         * however long the body takes. */
        xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(CFG_SENSOR_PERIOD_MS));

        timing_tick_begin();

        const int64_t now_us = esp_timer_get_time();

        for (int i = 0; i < CH_COUNT; i++) {
            chan_t *c = &s_chan[i];

            int raw = 0;
            if (adc_oneshot_read(s_adc, ADC_CH[i], &raw) != ESP_OK) {
                continue;        /* keep the previous value for this tick */
            }
            const uint16_t sample = (uint16_t)((raw < 0) ? 0 : raw);

            /* Seed the whole window with the first read, so the filter
             * starts on a real value rather than the zeros in s_chan. */
            if (!c->span_valid) {
                c->recent[0] = c->recent[1] = c->recent[2] = sample;
            }
            c->recent[c->recent_next] = sample;
            c->recent_next = (uint8_t)((c->recent_next + 1u) % 3u);
            c->raw = median3(c->recent[0], c->recent[1], c->recent[2]);

            track_span(c, c->raw, CFG_SENSOR_PERIOD_MS);

            const bool lit = decide_lit(c);

            /*
             * Debounce in time, not in samples: a level has to hold for
             * CFG_LDR_DEBOUNCE_MS (50 ms) before we believe it. That rejects
             * mains flicker at 100 Hz and the LDR's own settling, both of
             * which are faster than any real phase change.
             */
            if (lit != c->candidate) {
                c->candidate = lit;
                c->stable_ms = 0;
            } else if (c->candidate != c->level) {
                c->stable_ms += CFG_SENSOR_PERIOD_MS;

                if (c->stable_ms >= CFG_LDR_DEBOUNCE_MS) {
                    c->level = c->candidate;

                    /*
                     * Timestamp the edge where it actually happened -- when
                     * the level first changed -- not now, 50 ms later (60:
                     * the median filter adds one sample). The
                     * model measures cycle lengths from these timestamps, so
                     * a constant 50 ms bias would be harmless but an
                     * inconsistent one would not, and reporting the true
                     * instant costs one subtraction.
                     */
                    const light_event_t ev = {
                        .lamp = CH_LAMP[i],
                        .on   = c->level,
                        .t_us = now_us - (int64_t)(CFG_LDR_DEBOUNCE_MS +
                                                   CFG_SENSOR_PERIOD_MS) * 1000,
                    };

                    /* Timeout 0: this task must never block. A full event_q
                     * means the predict task has stalled, and dropping the
                     * edge is still better than missing a sample. */
                    if (xQueueSend(s_event_q, &ev, 0) != pdTRUE) {
                        timing_note_drop();
                    }
                    c->stable_ms = 0;
                }
            }
        }

        /* Timing probe, same as the junction: one toggle per sample. */
        probe_level = !probe_level;
        gpio_set_level(PIN_PROBE, probe_level ? 1 : 0);

        timing_tick_end();
    }
}

/* ------------------------------------------------------------------ start  */

void sensor_start(QueueHandle_t event_q, const task_cfg_t *cfg)
{
    s_event_q = event_q;
    memset(s_chan, 0, sizeof(s_chan));

    /*
     * ADC1, not ADC2: ADC2 shares hardware with the WiFi radio and reads fail
     * while WiFi is running. This board needs WiFi for MQTT, so both sensors
     * are on ADC1 (IO36 = ADC1_CH0, IO39 = ADC1_CH3).
     */
    const adc_oneshot_unit_init_cfg_t unit = {
        .unit_id  = ADC_UNIT_1,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit, &s_adc));

    /* 12 dB attenuation gives roughly 0.15-2.45 V of usable range, which
     * covers the whole swing of a 10k divider fed from 3V3. We only ever
     * compare readings against each other, so the non-linearity at the top of
     * the range does not matter and no calibration curve is needed. */
    const adc_oneshot_chan_cfg_t chan = {
        .atten    = CFG_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    for (int i = 0; i < CH_COUNT; i++) {
        ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc, ADC_CH[i], &chan));
    }

    const gpio_config_t probe = {
        .pin_bit_mask = 1ULL << PIN_PROBE,
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&probe));

    xTaskCreatePinnedToCore(sensor_task, "sensor", cfg->stack, NULL,
                            cfg->prio, NULL, cfg->core);

    ESP_LOGI(TAG, "LDRs on GPIO%d/GPIO%d, %u ms loop, prio %u core %d",
             PIN_LDR_RED, PIN_LDR_GREEN, (unsigned)CFG_SENSOR_PERIOD_MS,
             (unsigned)cfg->prio, (int)cfg->core);
}
