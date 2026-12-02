// Button test: debounce plus short/long press detection.
//
// Wiring: one leg of a momentary switch to GPIO33, the other leg to GND.
// The internal pull-up is enabled, so the pin reads 1 when released and 0 when pressed.
//
// Behaviour (same as the old unit):
//   - Debounce: the state must be stable for 30 ms before it counts.
//   - Long press: reported as soon as the button has been held for 500 ms.
//   - Short press: reported on release if it was held for less than 500 ms.
//
// The pin is polled every 10 ms, so timing resolution is about +/- 10 ms.

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"

#define BUTTON_GPIO       33
#define POLL_MS           10
#define DEBOUNCE_SAMPLES  3        // 3 x 10 ms = 30 ms
#define LONG_PRESS_MS     500

static const char *TAG = "button_test";

void app_main(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));

    ESP_LOGI(TAG, "ready: button on GPIO%d (short < %d ms, long >= %d ms)",
             BUTTON_GPIO, LONG_PRESS_MS, LONG_PRESS_MS);

    bool stable_pressed = false;      // debounced state
    bool last_raw = false;            // last raw reading
    int same_count = 0;               // consecutive identical raw readings
    int64_t press_start_us = 0;
    bool long_fired = false;

    unsigned n_short = 0, n_long = 0;

    while (1) {
        bool raw = (gpio_get_level(BUTTON_GPIO) == 0);   // pressed = low
        int64_t now = esp_timer_get_time();

        // Debounce: the raw reading must stay the same for DEBOUNCE_SAMPLES polls
        if (raw == last_raw) {
            if (same_count < DEBOUNCE_SAMPLES) {
                same_count++;
            }
        } else {
            last_raw = raw;
            same_count = 1;
        }

        if (same_count >= DEBOUNCE_SAMPLES && raw != stable_pressed) {
            stable_pressed = raw;
            if (stable_pressed) {
                press_start_us = now;
                long_fired = false;
            } else {
                int held_ms = (int)((now - press_start_us) / 1000);
                if (!long_fired) {
                    n_short++;
                    printf("SHORT press (held %d ms)   [short=%u long=%u]\n", held_ms, n_short, n_long);
                } else {
                    printf("  released after long press (held %d ms)\n", held_ms);
                }
            }
        }

        // Long press fires while the button is still held
        if (stable_pressed && !long_fired &&
            (now - press_start_us) >= (int64_t)LONG_PRESS_MS * 1000) {
            long_fired = true;
            n_long++;
            printf("LONG press                 [short=%u long=%u]\n", n_short, n_long);
        }

        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}
