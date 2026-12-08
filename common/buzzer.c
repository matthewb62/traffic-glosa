/*
 * buzzer.c -- one LEDC channel driving a buzzer, shared by both boards.
 *
 * Both boards have a buzzer wired the same way (pin -> buzzer -> GND), so the
 * primitive lives here and the per-board beep PATTERNS live with whatever owns
 * them: junction/buzzer_pattern.c for the crossing, car/indicator.c for the
 * countdown.
 *
 * Why LEDC rather than just driving the pin high: an ACTIVE buzzer has its own
 * oscillator and only needs DC, but a PASSIVE one is a bare piezo and makes no
 * sound at all without a waveform. A ~2 kHz 50% square wave is audible on
 * both, so the code does not have to know which one is in the kit -- worth it
 * for a part that gets swapped at the bench.
 */

#include "buzzer.h"

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_log.h"

static const char *TAG = "buzzer";

/* Low-speed mode: the only group present on every ESP32 variant, and the
 * high-speed group buys nothing at 2 kHz. */
#define BUZZER_SPEED_MODE LEDC_LOW_SPEED_MODE

/* 10-bit resolution gives a duty step of ~0.1%, far finer than needed, and
 * 2 kHz * 2^10 = 2.05 MHz, comfortably inside the 80 MHz APB clock's range. */
#define BUZZER_DUTY_RES   LEDC_TIMER_10_BIT
#define BUZZER_DUTY_ON    512      /* 50% of 2^10 */

static ledc_channel_t s_channel;
static bool           s_ready;

void buzzer_init(int pin, uint32_t freq_hz, int ledc_timer, int ledc_channel)
{
    s_channel = (ledc_channel_t)ledc_channel;

    const ledc_timer_config_t timer = {
        .speed_mode      = BUZZER_SPEED_MODE,
        .duty_resolution = BUZZER_DUTY_RES,
        .timer_num       = (ledc_timer_t)ledc_timer,
        .freq_hz         = freq_hz,
        .clk_cfg         = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer));

    const ledc_channel_config_t chan = {
        .gpio_num   = pin,
        .speed_mode = BUZZER_SPEED_MODE,
        .channel    = s_channel,
        .timer_sel  = (ledc_timer_t)ledc_timer,
        .duty       = 0,            /* start silent */
        .hpoint     = 0,
        /* .intr_type is deprecated in IDF v6.1 -- the driver handles the
         * interrupt itself -- so it is deliberately left unset. */
    };
    ESP_ERROR_CHECK(ledc_channel_config(&chan));

    /*
     * Disable the pad's internal pull-up and pull-down AFTER the LEDC driver
     * has taken the pin.
     *
     * This is not belt-and-braces, it is a real fault we hit on the bench:
     * pin_dump showed GPIO15 sitting with Pullup: 1. GPIO15 is MTDO, a
     * strapping pin, and the ESP32 enables a pull-up on it at reset. The LEDC
     * driver routes the pad and sets its function but does not touch the
     * pulls, and unlike the lamp pins this one never goes through
     * gpio_config() -- which is where every other pin on this board gets its
     * pulls explicitly turned off. So the reset-default pull-up survived.
     *
     * A ~45k internal pull-up sources on the order of 70 uA. That is nowhere
     * near enough to drive a buzzer or light an LED properly, but it is
     * easily enough to make an LED glow faintly in a dim room, and on a
     * passive buzzer it holds one terminal up while the driver is idle.
     *
     * Order matters: doing this before ledc_channel_config() would not work,
     * because taking the pad resets its configuration.
     */
    ESP_ERROR_CHECK(gpio_pullup_dis((gpio_num_t)pin));
    ESP_ERROR_CHECK(gpio_pulldown_dis((gpio_num_t)pin));

    s_ready = true;
    ESP_LOGI(TAG, "buzzer on GPIO%d at %lu Hz, pulls disabled",
             pin, (unsigned long)freq_hz);
}

void buzzer_set(bool on)
{
    if (!s_ready) {
        return;
    }
    /* Two register writes and no blocking, which is what makes this safe to
     * call straight from the 10 ms control loop. ledc_set_duty() only stages
     * the value; ledc_update_duty() latches it. */
    ledc_set_duty(BUZZER_SPEED_MODE, s_channel, on ? BUZZER_DUTY_ON : 0);
    ledc_update_duty(BUZZER_SPEED_MODE, s_channel);
}
