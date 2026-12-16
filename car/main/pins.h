/*
 * pins.h -- every GPIO the car board touches.
 *
 * From docs/DESIGN.md section 4 and docs/traffic-glosa_ wiring.html. The two LDRs sit
 * beside the junction's South red and South green lamps, each under a short
 * tube so room light cannot reach it.
 *
 * LDR divider: 3V3 -> LDR -> pin, pin -> 10k -> GND. A GL5528's resistance
 * FALLS as light rises, so more light = higher ADC reading.
 */
#pragma once

#include "hal/adc_types.h"

/* Sensors. ADC1 only: ADC2 is unavailable while WiFi is running, and this
 * board needs WiFi for MQTT. */
#define PIN_LDR_RED       36                /* A0 */
#define PIN_LDR_GREEN     39                /* A1 */
#define ADC_CH_LDR_RED    ADC_CHANNEL_0     /* IO36 = ADC1_CH0 */
#define ADC_CH_LDR_GREEN  ADC_CHANNEL_3     /* IO39 = ADC1_CH3 */

/*
 * Driver indicators. Two wirings, same as the junction's lamps:
 *   red   (waiting):  pin -> 220R -> LED -> GND   ACTIVE HIGH (push-pull)
 *   green (go soon):  5V  -> 220R -> LED -> pin   ACTIVE LOW  (open-drain)
 * A green LED drops about 3 V, which left almost nothing across the resistor
 * from a 3.3 V pin. The pin is never driven high: open-drain pulls it to GND
 * (lit) or lets go (dark), so the pad only sees 5 V minus the LED drop.
 */
#define PIN_LED_WAITING   25   /* D2, red:   on while stopped at red       */
#define PIN_LED_GO_SOON   26   /* D3, green: blinks faster as green nears  */

/* 1 = go-soon LED wired 5V -> 220R -> LED -> pin, open-drain, active low.
 * 0 = wired like the red one. indicator.c reads only this. */
#define LED_GO_SOON_ACTIVE_LOW  1

/* Countdown buzzer: short beeps in the last seconds before predicted green. */
#define PIN_BUZZER        13   /* D7 */

/* Reset-model button: pressed = LOW, internal pull-up (IO27 has one, unlike
 * the junction's IO34), falling-edge interrupt. */
#define PIN_RESET_BUTTON  27   /* D4 */

/* Timing probe: onboard LED, toggled once per sensor sample. */
#define PIN_PROBE          2   /* D9 */
