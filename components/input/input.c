#include <stdio.h>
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

typedef enum { BTN_REC, BTN_PRIVACY, BTN_COUNT } btn_id_t;

typedef struct {
    const char *name;
    int         gpio;
    bool        stable;               // debounced state, true = pressed
    bool        last_raw;
    int         same;                 // consecutive identical readings
    bool        fired;                // this press has already been reported
    bool        stuck_reported;
    int64_t     t_down;
} button_t;

static button_t s_btn[BTN_COUNT] = {
    [BTN_REC]     = { .name = "record",  .gpio = -1 },
    [BTN_PRIVACY] = { .name = "privacy", .gpio = -1 },
};
static bool s_started;

static bool read_pressed(const button_t *b)
{
    return gpio_get_level(b->gpio) == 0;      // pressed pulls the pin to ground
}

// A button already held at start-up must be released before it counts.
static void button_start(button_t *b, int64_t now)
{
    bool held = read_pressed(b);
    b->stable = held;
    b->last_raw = held;
    b->same = DEBOUNCE_SAMPLES;
    b->fired = held;
    b->stuck_reported = false;
    b->t_down = now;
    if (held) {
        logger_event("%s button held at start-up; release it before use", b->name);
    }
}

static void button_poll(btn_id_t id, int64_t now)
{
    button_t *b = &s_btn[id];
    bool raw = read_pressed(b);

    if (raw == b->last_raw) {
        if (b->same < DEBOUNCE_SAMPLES) {
            b->same++;
        }
    } else {
        b->last_raw = raw;
        b->same = 1;
    }

    if (b->same >= DEBOUNCE_SAMPLES && raw != b->stable) {
        b->stable = raw;
        if (b->stable) {
            b->t_down = now;
            b->fired = false;
            b->stuck_reported = false;

            // Privacy acts on the press itself, so blanking starts as soon as possible
            if (id == BTN_PRIVACY) {
                b->fired = true;
                logger_event("button: privacy");
                app_post_event(EVT_SHORT_PRESS, 0);
            }
        } else if (id == BTN_REC && !b->fired) {
            logger_event("button: record released early (hold to start or stop)");
        }
    }

    // Record acts on a long press, while the button is still held
    if (id == BTN_REC && b->stable && !b->fired && (now - b->t_down) >= (int64_t)LONG_PRESS_MS * 1000) {
        b->fired = true;
        logger_event("button: record (long press)");
        app_post_event(EVT_LONG_PRESS, 0);
    }

    if (b->stable && !b->stuck_reported && (now - b->t_down) >= (int64_t)STUCK_MS * 1000) {
        b->stuck_reported = true;
        char detail[48];
        snprintf(detail, sizeof(detail), "%s button held for over 10 s", b->name);
        logger_error(ERR_BUTTON_STUCK, detail);
    }
}

static void input_task(void *arg)
{
    (void)arg;
    int64_t now = timebase_now_us();
    for (int i = 0; i < BTN_COUNT; i++) {
        button_start(&s_btn[i], now);
    }

    while (1) {
        now = timebase_now_us();
        for (int i = 0; i < BTN_COUNT; i++) {
            button_poll((btn_id_t)i, now);
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}

esp_err_t input_init(int rec_gpio, int privacy_gpio)
{
    if (s_started) {
        return ESP_ERR_INVALID_STATE;
    }

    gpio_config_t io = {
        .pin_bit_mask = (1ULL << rec_gpio) | (1ULL << privacy_gpio),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) {
        return err;
    }
    s_btn[BTN_REC].gpio = rec_gpio;
    s_btn[BTN_PRIVACY].gpio = privacy_gpio;

    if (xTaskCreate(input_task, "input", TASK_STACK, NULL, TASK_PRIO, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s_started = true;
    logger_event("input ready: record on GPIO%d, privacy on GPIO%d", rec_gpio, privacy_gpio);
    return ESP_OK;
}