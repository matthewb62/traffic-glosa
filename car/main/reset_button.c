/*
 * reset_button.c -- IO27, pressed = low, internal pull-up.
 *
 * ISR -> task notification -> 50 ms debounce -> predict_reset_model().
 *
 * Identical structure to junction/pedestrian.c, and for the same reasons: the
 * handler cannot delay, cannot log and cannot take a lock, so all it does is
 * wake the task that can do all three. The difference worth noting in the
 * interview is the PULL-UP: this pin has an internal one and the junction's
 * IO34 does not, which is why the junction needs a resistor on the breadboard
 * and this does not.
 *
 * As on the junction, the ISR runs on core 0 (gpio_install_isr_service() is
 * called from app_main, which runs there) while its task is pinned to core 1,
 * so a press never interrupts the sensor loop.
 */

#include "reset_button.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"

#include "config.h"
#include "pins.h"
#include "predict.h"

static const char *TAG = "reset_btn";

static TaskHandle_t s_task;

static void IRAM_ATTR reset_isr(void *arg)
{
    (void)arg;
    BaseType_t higher_prio_woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_task, &higher_prio_woken);
    portYIELD_FROM_ISR(higher_prio_woken);
}

/* Priority CFG_PRIO_INDICATOR, core 1. It shares the indicator's priority
 * because both are "respond to the human" work: well above the reporting
 * tasks, well below acquisition. */
static void reset_button_task(void *arg)
{
    (void)arg;

    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        vTaskDelay(pdMS_TO_TICKS(CFG_BUTTON_DEBOUNCE_MS));

        if (gpio_get_level(PIN_RESET_BUTTON) == 0) {
            /* Logging here is fine: this task is not in any timed path and
             * runs at most a few times a minute, by hand. Seeing the reset
             * in the serial log is worth a great deal when the model is
             * misbehaving on the bench. */
            ESP_LOGI(TAG, "reset button: clearing the learned model");
            predict_reset_model();
        }

        /* Swallow the notifications the contact bounce left behind. */
        ulTaskNotifyTake(pdTRUE, 0);
    }
}

void reset_button_start(const task_cfg_t *cfg)
{
    const gpio_config_t btn = {
        .pin_bit_mask = 1ULL << PIN_RESET_BUTTON,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,   /* IO27 has one, so no resistor */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_NEGEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&btn));

    const BaseType_t ok = xTaskCreatePinnedToCore(
        reset_button_task, "reset_btn", cfg->stack, NULL,
        cfg->prio, &s_task, cfg->core);
    configASSERT(ok == pdPASS);

    ESP_ERROR_CHECK(gpio_install_isr_service(ESP_INTR_FLAG_IRAM));
    ESP_ERROR_CHECK(gpio_isr_handler_add(PIN_RESET_BUTTON, reset_isr, NULL));

    ESP_LOGI(TAG, "reset button on GPIO%d", PIN_RESET_BUTTON);
}
