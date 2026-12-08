/*
 * buzzer.h -- one LEDC square-wave channel driving a buzzer.
 *
 * Shared because both boards have a buzzer wired the same way (pin -> buzzer
 * -> GND) and both want the same primitive. Driving it from LEDC at ~2 kHz
 * 50% duty works for an active buzzer (which ignores the waveform) and for a
 * passive one (which needs it), so the team does not have to know which one is
 * in the kit.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* `pin` and the LEDC timer/channel come from the board's pins.h / config.h. */
void buzzer_init(int pin, uint32_t freq_hz, int ledc_timer, int ledc_channel);

/* Immediate on/off. A single LEDC duty write, safe to call from a control
 * task: it touches one register and never blocks. */
void buzzer_set(bool on);
