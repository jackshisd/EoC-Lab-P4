#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "input.h"
#include "app_state.h"
#include "errors.h"
#include "logger.h"
#include "timebase.h"

#define POLL_MS            10
#define DEBOUNCE_SAMPLES   3          // 3 x 10 ms = 30 ms
#define LONG_PRESS_MS      500
#define STUCK_MS           10000
#define TASK_STACK         3072
#define TASK_PRIO          4


static int  s_gpio = -1;
static bool s_started;

static bool read_pressed(void)
{
    return gpio_get_level(s_gpio) == 0;      // pressed pulls the pin to ground
}

static void input_task(void *arg)
{
    (void)arg;

    // A button already held at start-up must be released before it counts.
    bool held_at_start = read_pressed();
    bool stable = held_at_start;             // debounced state, true = pressed
    bool last_raw = held_at_start;
    int  same = DEBOUNCE_SAMPLES;            // consecutive identical readings
    bool long_fired = held_at_start;
    bool stuck_reported = false;
    int64_t t_down = timebase_now_us();

    if (held_at_start) {
        logger_event("button held at start-up; release it before use");
    }

    while (1) {
        bool raw = read_pressed();
        int64_t now = timebase_now_us();

        if (raw == last_raw) {
            if (same < DEBOUNCE_SAMPLES) {
                same++;
            }
        } else {
            last_raw = raw;
            same = 1;
        }

        if (same >= DEBOUNCE_SAMPLES && raw != stable) {
            stable = raw;
            if (stable) {
                t_down = now;
                long_fired = false;
                stuck_reported = false;
            } else if (!long_fired) {
                logger_event("button: short press");
                app_post_event(EVT_SHORT_PRESS, 0);
            }
        }

        // The long press fires while the button is still held
        if (stable && !long_fired && (now - t_down) >= (int64_t)LONG_PRESS_MS * 1000) {
            long_fired = true;
            logger_event("button: long press");
            app_post_event(EVT_LONG_PRESS, 0);
        }

        if (stable && !stuck_reported && (now - t_down) >= (int64_t)STUCK_MS * 1000) {
            stuck_reported = true;
            logger_error(ERR_BUTTON_STUCK, "held for over 10 s");
        }

        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}

esp_err_t input_init(int gpio)
{
    if (s_started) {
        return ESP_ERR_INVALID_STATE;
    }

    gpio_config_t io = {
        .pin_bit_mask = 1ULL << gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) {
        return err;
    }
    s_gpio = gpio;

    if (xTaskCreate(input_task, "input", TASK_STACK, NULL, TASK_PRIO, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s_started = true;
    logger_event("input ready: button on GPIO%d", gpio);
    return ESP_OK;
}