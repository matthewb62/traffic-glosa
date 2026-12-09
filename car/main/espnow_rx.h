/*
 * espnow_rx.h -- the car's receiver for the junction's phase broadcast.
 *
 * There is no task here at all. ESP-NOW delivers into a callback on the WiFi
 * task (core 0), and all the callback does is copy the packet into one slot
 * with a timestamp. Anything more would mean doing work in a driver callback,
 * which is the same mistake as doing work in an ISR.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "protocol.h"

/* Must be called after mqtt_link_start(), which owns WiFi bring-up. */
void espnow_rx_start(void);

/*
 * The most recent packet, and how long ago it arrived.
 *
 * Returns false if nothing has ever been received. The caller decides whether
 * `age_ms` is fresh enough to trust -- predict.c uses
 * CFG_BROADCAST_FRESH_MS (1 s), which at a 5 Hz broadcast tolerates four
 * lost packets before falling back to the learned model.
 */
bool espnow_rx_get(espnow_phase_t *out, uint32_t *age_ms);

/* Receive counters, for the log and the bring-up checklist. */
void espnow_rx_counts(uint32_t *received, uint32_t *rejected);
