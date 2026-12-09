/*
 * espnow_tx.h -- the junction's phase broadcast ("connected mode").
 *
 * Priority 4, core 0, 5 Hz. This is the "nice to have" half of the project's
 * pitch: where a junction DOES publish its phase, a car should use it; where
 * it does not, the car falls back on what it learned by watching. Switching
 * this off live is the demo that shows both halves working.
 *
 * Because it is nice-to-have, it sits at priority 4 -- above the network
 * stack but below the host link, and nowhere near the control loop.
 */
#pragma once

#include <stdbool.h>

#include "protocol.h"
#include "task_cfg.h"

/* Must be called after mqtt_link_start(), which owns WiFi bring-up. */
void espnow_tx_start(const task_cfg_t *cfg);

/*
 * Hand the current phase over for broadcasting. Called from the CONTROL TASK
 * once per 10 ms tick, so it must never block -- see espnow_tx.c for how.
 * `enabled` is the FSM's broadcast flag; when false the packet is still
 * accepted but nothing is transmitted.
 */
void espnow_tx_publish(const espnow_phase_t *phase, bool enabled);

/* Transmit counters, for the log and the bring-up checklist. */
void espnow_tx_counts(uint32_t *sent, uint32_t *failed);
