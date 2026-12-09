/*
 * stub/esp_timer.h -- host stand-in for the IDF esp_timer.
 *
 * common/timing.c needs exactly one thing from the IDF: a microsecond
 * clock. Stubbing it lets the timing instrumentation -- which is the
 * project timing evidence -- be tested against a clock the test drives by
 * hand, so a 4.8 s diagnostic gap or a period of exactly 11000 us becomes
 * an assertion rather than something you hope to catch on a scope.
 *
 * The test defines esp_timer_get_time() itself.
 */
#pragma once

#include <stdint.h>

int64_t esp_timer_get_time(void);
