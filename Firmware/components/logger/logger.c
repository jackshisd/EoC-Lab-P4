#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "logger.h"
#include "errors.h"
#include "timebase.h"

#define LOGGER_MSG_MAX     128
#define LOGGER_TASK_STACK  4096
#define LOGGER_TASK_PRIO   2

static const char *TAG = "log";

// Protects everything below. Held only for short copies, never while calling the sink.
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static char     s_ring[LOGGER_RING_LINES][LOGGER_LINE_MAX];
static size_t   s_tail;          // index of the oldest line
static size_t   s_count;         // lines in the ring
static uint32_t s_dropped;       // lines dropped and not yet reported
static bool     s_busy;          // the logger task is delivering a line to the sink

static logger_sink_fn    s_sink;
static logger_context_fn s_ctx;
static TaskHandle_t      s_task;

// ---------------------------------------------------------------------------
// Formatting
// ---------------------------------------------------------------------------
static void make_line(char *out, size_t n, const char *msg)
{
    int64_t ms = timebase_now_us() / 1000;
    size_t off = (size_t)snprintf(out, n, "t=%02d:%02d:%02d.%03d",
                                  (int)(ms / 3600000), (int)((ms / 60000) % 60),
                                  (int)((ms / 1000) % 60), (int)(ms % 1000));
    if (off >= n) {
        return;
    }

    if (timebase_wall_valid()) {
        char wall[32];
        timebase_wall_string(wall, sizeof(wall));
        off += (size_t)snprintf(out + off, n - off, " [%s]", wall);
        if (off >= n) {
            return;
        }
    }

    logger_context_fn ctx = s_ctx;
    if (ctx) {
        char c[48];
        c[0] = '\0';
        ctx(c, sizeof(c));
        if (c[0] != '\0') {
            off += (size_t)snprintf(out + off, n - off, " %s", c);
            if (off >= n) {
                return;
            }
        }
    }

    snprintf(out + off, n - off, " %s", msg);
}

// ---------------------------------------------------------------------------
// Ring buffer
// ---------------------------------------------------------------------------
static void enqueue(const char *line)
{
    portENTER_CRITICAL(&s_lock);
    if (s_count == LOGGER_RING_LINES) {          // full: drop the oldest line
        s_tail = (s_tail + 1) % LOGGER_RING_LINES;
        s_count--;
        s_dropped++;
    }
    size_t idx = (s_tail + s_count) % LOGGER_RING_LINES;
    strncpy(s_ring[idx], line, LOGGER_LINE_MAX - 1);
    s_ring[idx][LOGGER_LINE_MAX - 1] = '\0';
    s_count++;
    portEXIT_CRITICAL(&s_lock);

    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}

// Deliver everything buffered to the sink, if one is attached. When nothing is left, call the
// sink once with NULL so it can flush.
static void drain(void)
{
    char line[LOGGER_LINE_MAX];

    while (1) {
        logger_sink_fn sink;
        uint32_t dropped = 0;
        bool have_line = false;

        portENTER_CRITICAL(&s_lock);
        sink = s_sink;
        if (sink) {
            if (s_dropped > 0) {
                dropped = s_dropped;
                s_dropped = 0;
            } else if (s_count > 0) {
                strncpy(line, s_ring[s_tail], LOGGER_LINE_MAX - 1);
                line[LOGGER_LINE_MAX - 1] = '\0';
                s_tail = (s_tail + 1) % LOGGER_RING_LINES;
                s_count--;
                have_line = true;
            }
            s_busy = true;           // delivering a line, or making the end-of-batch call
        }
        portEXIT_CRITICAL(&s_lock);

        if (sink == NULL) {
            return;
        }

        if (dropped > 0) {
            char msg[LOGGER_MSG_MAX];
            snprintf(msg, sizeof(msg), "log lines dropped: %u", (unsigned)dropped);
            make_line(line, sizeof(line), msg);
            sink(line);
        } else if (have_line) {
            sink(line);
        } else {
            sink(NULL);              // nothing left: let the sink flush
        }

        portENTER_CRITICAL(&s_lock);
        s_busy = false;
        portEXIT_CRITICAL(&s_lock);

        if (dropped == 0 && !have_line) {
            return;
        }
    }
}

static void logger_task(void *arg)
{
    (void)arg;
    while (1) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
        drain();
    }
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
void logger_init(void)
{
    if (s_task) {
        return;
    }
    if (xTaskCreate(logger_task, "logger", LOGGER_TASK_STACK, NULL, LOGGER_TASK_PRIO, &s_task) != pdPASS) {
        s_task = NULL;
        ESP_LOGE(TAG, "could not start the logger task; lines stay in RAM");
        return;
    }
    ESP_LOGI(TAG, "logger ready");
}

void logger_set_sink(logger_sink_fn fn)
{
    portENTER_CRITICAL(&s_lock);
    s_sink = fn;
    portEXIT_CRITICAL(&s_lock);

    if (fn) {
        if (s_task) {
            xTaskNotifyGive(s_task);
        }
        return;
    }

    // Detaching: wait for a delivery that is already in progress (up to 1 s).
    for (int i = 0; i < 200; i++) {
        portENTER_CRITICAL(&s_lock);
        bool busy = s_busy;
        portEXIT_CRITICAL(&s_lock);
        if (!busy) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void logger_set_context(logger_context_fn fn)
{
    s_ctx = fn;
}

void logger_event(const char *fmt, ...)
{
    char msg[LOGGER_MSG_MAX];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    ESP_LOGI(TAG, "%s", msg);

    char line[LOGGER_LINE_MAX];
    make_line(line, sizeof(line), msg);
    enqueue(line);
}

void logger_error(int code, const char *detail)
{
    err_report(code, detail);

    char msg[LOGGER_MSG_MAX];
    snprintf(msg, sizeof(msg), "E%d %s [%c]%s%s", code, err_name(code), err_severity_char(code),
             detail ? " - " : "", detail ? detail : "");

    char line[LOGGER_LINE_MAX];
    make_line(line, sizeof(line), msg);
    enqueue(line);
}

void logger_boot_reason(void)
{
    esp_reset_reason_t r = esp_reset_reason();
    const char *name = "UNKNOWN";
    int code = 0;

    switch (r) {
    case ESP_RST_POWERON:   name = "POWERON";   break;
    case ESP_RST_EXT:       name = "EXT";       break;
    case ESP_RST_SW:        name = "SW";        break;
    case ESP_RST_PANIC:     name = "PANIC";     code = ERR_RESET_PANIC;    break;
    case ESP_RST_INT_WDT:   name = "INT_WDT";   code = ERR_RESET_WATCHDOG; break;
    case ESP_RST_TASK_WDT:  name = "TASK_WDT";  code = ERR_RESET_WATCHDOG; break;
    case ESP_RST_WDT:       name = "WDT";       code = ERR_RESET_WATCHDOG; break;
    case ESP_RST_BROWNOUT:  name = "BROWNOUT";  code = ERR_RESET_BROWNOUT; break;
    case ESP_RST_DEEPSLEEP: name = "DEEPSLEEP"; code = ERR_RESET_OTHER;    break;
    case ESP_RST_SDIO:      name = "SDIO";      code = ERR_RESET_OTHER;    break;
    default:                name = "UNKNOWN";   code = ERR_RESET_OTHER;    break;
    }

    logger_event("boot reason: %s", name);
    if (code != 0) {
        logger_error(code, name);
    }
}

bool logger_flush(uint32_t timeout_ms)
{
    int64_t deadline = timebase_now_us() + (int64_t)timeout_ms * 1000;

    if (s_task) {
        xTaskNotifyGive(s_task);
    }

    while (1) {
        portENTER_CRITICAL(&s_lock);
        bool done = (s_count == 0 && s_dropped == 0 && !s_busy);
        portEXIT_CRITICAL(&s_lock);

        if (done) {
            return true;
        }
        if (timebase_now_us() >= deadline) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

size_t logger_pending_count(void)
{
    portENTER_CRITICAL(&s_lock);
    size_t n = s_count;
    portEXIT_CRITICAL(&s_lock);
    return n;
}

uint32_t logger_dropped_count(void)
{
    portENTER_CRITICAL(&s_lock);
    uint32_t n = s_dropped;
    portEXIT_CRITICAL(&s_lock);
    return n;
}