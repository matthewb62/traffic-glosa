/*
 * pins.h -- every GPIO the junction board touches. Nothing outside this file
 * contains a pin number, so moving a wire is a one-line change here.
 *
 * Taken from docs/DESIGN.md section 4 and docs/traffic-glosa_ wiring.html.
 *
 * Two lamp wirings, because green LEDs need a higher supply than red/amber:
 *   red, amber:  pin -> 220R -> LED -> GND          ACTIVE HIGH (push-pull)
 *   green:       5V  -> 220R -> LED -> pin          ACTIVE LOW  (open-drain)
 * A green LED drops roughly 3 V, so from a 3.3 V pin only ~0.3 V was left
 * across the resistor and it barely lit. From 5 V there is ~2 V across it.
 * The pin is never driven high on a green: open-drain either pulls it to GND
 * (lit) or lets go (dark), so the pad only ever sees 5 V minus the LED drop,
 * an estimated 2.2-3.2 V (DESIGN.md section 3). That is why the LED must
 * always be in that path -- 5 V straight onto an ESP32 pin would damage it.
 *
 * Module caveat: IO16 and IO17 (West red and amber) are only free on an
 * ESP32-WROOM module. On a WROVER they are wired to PSRAM and these two lamps
 * must be moved -- see docs/BRINGUP.md step 0.
 */
#pragma once

/* Lamp outputs, indexed by approach_t (N, E, S, W) in lights.c. */
#define PIN_N_RED     25   /* D2    */
#define PIN_N_AMBER   26   /* D3    */
#define PIN_N_GREEN   27   /* D4    */

#define PIN_E_RED     19   /* MISO  */
#define PIN_E_AMBER   23   /* MOSI  */
#define PIN_E_GREEN   18   /* SCK   */

#define PIN_S_RED     14   /* BCLK  */
#define PIN_S_AMBER   22   /* SCL   */
#define PIN_S_GREEN   21   /* SDA   */

#define PIN_W_RED     17   /* LRCK  -- WROOM only */
#define PIN_W_AMBER   16   /* DI    -- WROOM only */
#define PIN_W_GREEN    4   /* DO    */

/* 1 = every green lamp (the four _GREEN pins above and PIN_PED_GREEN) is
 * wired 5V -> 220R -> LED -> pin and driven open-drain, active low.
 * 0 = greens wired like every other lamp. lights.c reads only this. */
#define LAMP_GREEN_ACTIVE_LOW  1

/* Pedestrian crossing head: red and green only, no amber. */
#define PIN_PED_RED   13   /* D7    */
#define PIN_PED_GREEN  5   /* D8    -- strapping pin, safe as an output after boot */

/* Crossing buzzer. Strapping pin (MTDO); safe as an output after boot. */
#define PIN_BUZZER    15   /* A4    */

/* Crossing button: pressed = LOW, external 10k pull-up to 3V3.
 * IO34 is input-only and has NO internal pull-up, so that resistor is not
 * optional -- without it the input floats and the ISR free-runs. */
#define PIN_BUTTON    34   /* A2    */

/* Timing probe: the onboard LED, toggled once per control tick so the 10 ms
 * period can be confirmed on a scope or logic analyser. */
#define PIN_PROBE      2   /* D9    */
