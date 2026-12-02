#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_system.h"
#include "app_state.h"
#include "errors.h"
#include "logger.h"
#include "timebase.h"

#define QUEUE_LEN           16
#define TASK_STACK          8192
#define TASK_PRIO           5
#define MAX_START_FAILURES  3
#define BLOCKED_NOTICE_US   (3 * 1000000LL)
#define MIN_SAVING_US       (600 * 1000LL)        // keep the SAVING screen up at least this long
#define SAVED_NOTICE_US     (3 * 1000000LL)       // how long the SAVED screen shows

typedef struct {
    app_evt_t evt;
    int32_t   arg;
} msg_t;

static const char *TAG = "app";

// Protects s_st and s_inflight. Held only for short copies, never while logging or in a hook.
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static QueueHandle_t      s_q;
static const app_hooks_t *s_hooks;
static app_status_t       s_st;
static int                s_inflight;        // events posted but not yet handled
static atomic_int         s_paused;          // read by the capture gate
static int                s_start_failures;  // state machine task only

// Input that arrives while BOOT is still running is held and applied after BOOT_DONE.
#define MAX_HELD 4
static msg_t              s_held[MAX_HELD];  // state machine task only
static int                s_held_n;

// ---------------------------------------------------------------------------
// Names
// ---------------------------------------------------------------------------
const char *app_state_name(app_state_t s)
{
    switch (s) {
    case APP_BOOT:      return "BOOT";
    case APP_IDLE:      return "IDLE";
    case APP_STARTING:  return "STARTING";
    case APP_RECORDING: return "RECORDING";
    case APP_STOPPING:  return "STOPPING";
    case APP_ERROR:     return "ERROR";
    }
    return "?";
}

const char *app_event_name(app_evt_t e)
{
    switch (e) {
    case EVT_BOOT_DONE:    return "BOOT_DONE";
    case EVT_LONG_PRESS:   return "LONG_PRESS";
    case EVT_SHORT_PRESS:  return "SHORT_PRESS";
    case EVT_START:        return "START";
    case EVT_STOP:         return "STOP";
    case EVT_PAUSE:        return "PAUSE";
    case EVT_RESUME:       return "RESUME";
    case EVT_FAULT:        return "FAULT";
    case EVT_USB_ATTACHED: return "USB_ATTACHED";
    case EVT_USB_DETACHED: return "USB_DETACHED";
    case EVT_USB_EJECTED:  return "USB_EJECTED";
    }
    return "?";
}

// ---------------------------------------------------------------------------
// Status
// ---------------------------------------------------------------------------
void app_get_status(app_status_t *out)
{
    portENTER_CRITICAL(&s_lock);
    *out = s_st;
    portEXIT_CRITICAL(&s_lock);

    out->paused = atomic_load(&s_paused) != 0;
    out->rec_elapsed_us = (out->state == APP_RECORDING && out->rec_start_us != 0)
                              ? timebase_now_us() - out->rec_start_us
                              : 0;
}

bool gate_is_paused(void)
{
    return atomic_load(&s_paused) != 0;
}

// Adds "state=RECORDING paused=0" to every log line.
static void log_context(char *buf, size_t len)
{
    app_status_t st;
    app_get_status(&st);
    snprintf(buf, len, "state=%s paused=%d", app_state_name(st.state), st.paused ? 1 : 0);
}

static void set_state(app_state_t ns)
{
    portENTER_CRITICAL(&s_lock);
    app_state_t old = s_st.state;
    s_st.state = ns;
    portEXIT_CRITICAL(&s_lock);
    logger_event("state %s -> %s", app_state_name(old), app_state_name(ns));
}

static void set_warning(bool on, int code)
{
    portENTER_CRITICAL(&s_lock);
    s_st.warning = on;
    if (code != 0 || !on) {
        s_st.err_code = on ? code : 0;
    }
    portEXIT_CRITICAL(&s_lock);
}

// Returns the previous value.
static bool set_usb_host(bool held)
{
    portENTER_CRITICAL(&s_lock);
    bool old = s_st.usb_host;
    s_st.usb_host = held;
    if (!held) {
        s_st.blocked_until_us = 0;
    }
    portEXIT_CRITICAL(&s_lock);
    return old;
}

static void set_pause(bool on)
{
    int was = atomic_exchange(&s_paused, on ? 1 : 0);
    if ((was != 0) != on) {
        logger_event(on ? "pause ON" : "pause OFF");
    }
}

static void enter_error(int code)
{
    set_warning(true, code);
    set_state(APP_ERROR);
}

// ---------------------------------------------------------------------------
// Card handoff (design doc section 16)
// ---------------------------------------------------------------------------
static void export_card(void)
{
    int code = (s_hooks && s_hooks->card_export) ? s_hooks->card_export() : 0;
    if (code != 0) {
        logger_error(code, "card export failed");
        set_warning(true, code);
    } else {
        logger_event("card exported to the USB host");
    }
}

static void reclaim_card(void)
{
    int code = (s_hooks && s_hooks->card_reclaim) ? s_hooks->card_reclaim() : 0;
    if (code != 0) {
        logger_error(code, "card reclaim failed");
        set_warning(true, code);
    } else {
        logger_event("card back with the firmware");
    }
}

// ---------------------------------------------------------------------------
// Recording start and stop
// ---------------------------------------------------------------------------
static void do_start(void)
{
    set_state(APP_STARTING);
    set_warning(false, 0);                 // a new session clears the "!" marker
    timebase_session_begin();

    int code = (s_hooks && s_hooks->start) ? s_hooks->start() : 0;
    if (code == 0) {
        s_start_failures = 0;
        portENTER_CRITICAL(&s_lock);
        s_st.rec_start_us = timebase_now_us();
        s_st.session_count++;
        portEXIT_CRITICAL(&s_lock);
        set_state(APP_RECORDING);
        return;
    }

    timebase_session_end();
    logger_error(code, "start failed");
    s_start_failures++;
    set_warning(true, code);
    if (s_start_failures >= MAX_START_FAILURES) {
        enter_error(code);
    } else {
        set_state(APP_IDLE);
    }
}

static void do_stop(void)
{
    int64_t t_stop = timebase_now_us();
    int64_t rec_us;
    portENTER_CRITICAL(&s_lock);
    rec_us = (s_st.rec_start_us != 0) ? (t_stop - s_st.rec_start_us) : 0;
    portEXIT_CRITICAL(&s_lock);

    set_state(APP_STOPPING);

    int code = (s_hooks && s_hooks->stop) ? s_hooks->stop() : 0;
    timebase_session_end();
    if (code != 0) {
        logger_error(code, "stop failed");
        set_warning(true, code);
    }

    // Keep the SAVING screen up long enough to read, even if the hook was quick
    int64_t spent = timebase_now_us() - t_stop;
    if (spent < MIN_SAVING_US) {
        vTaskDelay(pdMS_TO_TICKS((MIN_SAVING_US - spent) / 1000));
    }

    atomic_store(&s_paused, 0);            // pause (and any armed pause) ends with the session
    portENTER_CRITICAL(&s_lock);
    s_st.rec_start_us = 0;
    s_st.last_rec_us = rec_us;
    s_st.saved_until_us = timebase_now_us() + SAVED_NOTICE_US;
    bool usb = s_st.usb_host;
    portEXIT_CRITICAL(&s_lock);
    set_state(APP_IDLE);

    if (usb) {
        export_card();                     // the host is still attached
    }
}

static void request_start(void)
{
    app_status_t st;
    app_get_status(&st);
    if (st.usb_host) {
        portENTER_CRITICAL(&s_lock);
        s_st.blocked_until_us = timebase_now_us() + BLOCKED_NOTICE_US;
        portEXIT_CRITICAL(&s_lock);
        logger_error(ERR_RECORD_BLOCKED_BY_USB, NULL);
        return;
    }
    do_start();
}

static void do_reboot(void)
{
    logger_event("rebooting");
    logger_flush(500);
    if (s_hooks && s_hooks->reboot) {
        s_hooks->reboot();
    } else {
        esp_restart();
    }
}

// ---------------------------------------------------------------------------
// Event handling
// ---------------------------------------------------------------------------
static void ignored(const msg_t *m, app_state_t s)
{
    logger_event("event %s ignored in %s", app_event_name(m->evt), app_state_name(s));
}

static bool is_user_input(app_evt_t e)
{
    return e == EVT_LONG_PRESS || e == EVT_SHORT_PRESS || e == EVT_START ||
           e == EVT_STOP || e == EVT_PAUSE || e == EVT_RESUME;
}

static void hold(const msg_t *m)
{
    if (s_held_n < MAX_HELD) {
        s_held[s_held_n++] = *m;
        logger_event("event %s held until boot is done", app_event_name(m->evt));
    } else {
        logger_event("event %s dropped during boot (hold list full)", app_event_name(m->evt));
    }
}

static void handle_fault(int code, app_state_t s)
{
    logger_error(code, NULL);

    switch (err_severity(code)) {
    case ERR_SEV_INFO:
        break;
    case ERR_SEV_WARN:
    case ERR_SEV_RECOVERABLE:
        set_warning(true, code);
        break;
    case ERR_SEV_FATAL:
        if (s == APP_ERROR) {
            break;
        }
        if (s == APP_RECORDING) {
            do_stop();                     // save what can be saved
        }
        enter_error(code);
        break;
    }
}

static void handle(const msg_t *m)
{
    app_status_t st;
    app_get_status(&st);
    app_state_t s = st.state;

    if (s == APP_BOOT && is_user_input(m->evt)) {
        hold(m);
        return;
    }

    switch (m->evt) {
    case EVT_BOOT_DONE:
        if (s == APP_BOOT) {
            set_state(APP_IDLE);
            if (st.usb_host) {
                export_card();             // a host was already attached during boot
            }

            // Apply what was pressed while the device was warming up, in order
            msg_t held[MAX_HELD];
            int n = s_held_n;
            memcpy(held, s_held, sizeof(held));
            s_held_n = 0;
            for (int i = 0; i < n; i++) {
                logger_event("applying %s, held during boot", app_event_name(held[i].evt));
                handle(&held[i]);
            }
        } else {
            logger_error(ERR_INVALID_TRANSITION, "BOOT_DONE outside BOOT");
        }
        break;

    case EVT_LONG_PRESS:
        if (s == APP_IDLE) {
            request_start();
        } else if (s == APP_RECORDING) {
            do_stop();
        } else if (s == APP_ERROR) {
            do_reboot();
        } else {
            ignored(m, s);
        }
        break;

    case EVT_SHORT_PRESS:
        if (s == APP_RECORDING || s == APP_IDLE) {
            set_pause(!st.paused);          // in IDLE this arms or clears the pause for the next recording
        } else {
            ignored(m, s);
        }
        break;

    case EVT_START:
        if (s == APP_IDLE) {
            request_start();
        } else {
            ignored(m, s);
        }
        break;

    case EVT_STOP:
        if (s == APP_RECORDING) {
            do_stop();
        } else {
            ignored(m, s);
        }
        break;

    case EVT_PAUSE:
    case EVT_RESUME:
        if (s == APP_RECORDING || s == APP_IDLE) {
            set_pause(m->evt == EVT_PAUSE);
        } else {
            ignored(m, s);
        }
        break;

    case EVT_FAULT:
        handle_fault((int)m->arg, s);
        break;

    case EVT_USB_ATTACHED: {
        bool was = set_usb_host(true);
        if (!was && s == APP_IDLE) {
            export_card();                 // while recording, this waits until the session stops
        }
        break;
    }

    case EVT_USB_DETACHED:
    case EVT_USB_EJECTED: {
        bool was = set_usb_host(false);
        if (was && s == APP_IDLE) {
            reclaim_card();
        }
        break;
    }

    default:
        logger_error(ERR_INVALID_TRANSITION, "unknown event");
        break;
    }
}

static void app_task(void *arg)
{
    (void)arg;
    msg_t m;
    while (1) {
        if (xQueueReceive(s_q, &m, portMAX_DELAY) == pdTRUE) {
            handle(&m);
            portENTER_CRITICAL(&s_lock);
            s_inflight--;
            portEXIT_CRITICAL(&s_lock);
        }
    }
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
esp_err_t app_state_init(const app_hooks_t *hooks)
{
    if (s_q != NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    s_hooks = hooks;
    memset(&s_st, 0, sizeof(s_st));
    s_st.state = APP_BOOT;
    atomic_store(&s_paused, 0);

    s_q = xQueueCreate(QUEUE_LEN, sizeof(msg_t));
    if (s_q == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(app_task, "app_state", TASK_STACK, NULL, TASK_PRIO, NULL) != pdPASS) {
        vQueueDelete(s_q);
        s_q = NULL;
        return ESP_ERR_NO_MEM;
    }

    logger_set_context(log_context);
    logger_event("app_state ready");
    return ESP_OK;
}

static bool is_critical(app_evt_t e)
{
    return e == EVT_STOP || e == EVT_LONG_PRESS || e == EVT_FAULT || e == EVT_BOOT_DONE;
}

esp_err_t app_post_event(app_evt_t evt, int32_t arg)
{
    if (s_q == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    msg_t m = { .evt = evt, .arg = arg };

    portENTER_CRITICAL(&s_lock);
    s_inflight++;
    portEXIT_CRITICAL(&s_lock);

    if (xQueueSend(s_q, &m, 0) == pdTRUE) {
        return ESP_OK;
    }

    // The queue is full. A critical event drops the oldest queued event to make room.
    if (is_critical(evt)) {
        msg_t dropped;
        if (xQueueReceive(s_q, &dropped, 0) == pdTRUE) {
            portENTER_CRITICAL(&s_lock);
            s_inflight--;                  // the dropped event will never be handled
            portEXIT_CRITICAL(&s_lock);
            if (xQueueSend(s_q, &m, 0) == pdTRUE) {
                logger_error(ERR_INPUT_QUEUE_FULL, "dropped the oldest event to keep a critical one");
                return ESP_OK;
            }
        }
    }

    portENTER_CRITICAL(&s_lock);
    s_inflight--;
    portEXIT_CRITICAL(&s_lock);
    logger_error(ERR_INPUT_QUEUE_FULL, app_event_name(evt));
    return ESP_ERR_NO_MEM;
}

bool app_flush(uint32_t timeout_ms)
{
    int64_t deadline = timebase_now_us() + (int64_t)timeout_ms * 1000;

    while (1) {
        portENTER_CRITICAL(&s_lock);
        int n = s_inflight;
        portEXIT_CRITICAL(&s_lock);

        if (n == 0) {
            return true;
        }
        if (timebase_now_us() >= deadline) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
}

void app_state_test_reset(void)
{
    portENTER_CRITICAL(&s_lock);
    memset(&s_st, 0, sizeof(s_st));
    s_st.state = APP_BOOT;
    portEXIT_CRITICAL(&s_lock);
    atomic_store(&s_paused, 0);
    s_start_failures = 0;
    s_held_n = 0;
    timebase_session_end();
    ESP_LOGI(TAG, "state machine reset to BOOT (test)");
}