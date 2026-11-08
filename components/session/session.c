#include <stdio.h>
#include <string.h>
#include "session.h"
#include "errors.h"
#include "logger.h"
#include "timebase.h"

typedef struct {
    session_stage_t stage;
    bool            started;
} slot_t;

static slot_t        s_slots[SESSION_MAX_STAGES];
static int           s_count;
static volatile bool s_active;

static int (*s_card_export)(void);
static int (*s_card_reclaim)(void);

static int elapsed_ms(int64_t t0)
{
    return (int)((timebase_now_us() - t0) / 1000);
}

// Stop the first n stages, in reverse, ignoring their errors apart from logging them.
static void rollback(int n)
{
    for (int i = n - 1; i >= 0; i--) {
        if (!s_slots[i].started) {
            continue;
        }
        int code = s_slots[i].stage.stop ? s_slots[i].stage.stop() : 0;
        s_slots[i].started = false;
        if (code != 0) {
            char detail[64];
            snprintf(detail, sizeof(detail), "stage %s failed to stop during rollback", s_slots[i].stage.name);
            logger_error(code, detail);
        }
    }
}

static int session_start(void)
{
    if (s_active) {
        logger_error(ERR_INVALID_TRANSITION, "session start while a session is active");
        return ERR_INVALID_TRANSITION;
    }

    for (int i = 0; i < s_count; i++) {
        s_slots[i].started = false;
    }

    for (int i = 0; i < s_count; i++) {
        int64_t t0 = timebase_now_us();
        int code = s_slots[i].stage.start ? s_slots[i].stage.start() : 0;

        if (code != 0) {
            char detail[64];
            snprintf(detail, sizeof(detail), "stage %s failed to start", s_slots[i].stage.name);
            logger_error(code, detail);
            rollback(i);
            return code;
        }
        s_slots[i].started = true;
        logger_event("session: %s started (%d ms)", s_slots[i].stage.name, elapsed_ms(t0));
    }

    s_active = true;
    return 0;
}

static int session_stop(void)
{
    if (!s_active) {
        return 0;
    }

    int first_error = 0;
    for (int i = s_count - 1; i >= 0; i--) {
        if (!s_slots[i].started) {
            continue;
        }

        int64_t t0 = timebase_now_us();
        int code = s_slots[i].stage.stop ? s_slots[i].stage.stop() : 0;
        s_slots[i].started = false;

        if (code != 0) {
            char detail[64];
            snprintf(detail, sizeof(detail), "stage %s failed to stop", s_slots[i].stage.name);
            logger_error(code, detail);
            if (first_error == 0) {
                first_error = code;
            }
        } else {
            logger_event("session: %s stopped (%d ms)", s_slots[i].stage.name, elapsed_ms(t0));
        }
    }

    s_active = false;
    return first_error;
}

static int session_card_export(void)
{
    return s_card_export ? s_card_export() : 0;
}

static int session_card_reclaim(void)
{
    return s_card_reclaim ? s_card_reclaim() : 0;
}

// ---------------------------------------------------------------------------
esp_err_t session_register_stage(const session_stage_t *stage)
{
    if (stage == NULL || stage->name == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_active) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_count >= SESSION_MAX_STAGES) {
        return ESP_ERR_NO_MEM;
    }

    s_slots[s_count].stage = *stage;
    s_slots[s_count].started = false;
    s_count++;
    return ESP_OK;
}

esp_err_t session_register_card_ops(int (*card_export)(void), int (*card_reclaim)(void))
{
    s_card_export = card_export;
    s_card_reclaim = card_reclaim;
    return ESP_OK;
}

const app_hooks_t *session_hooks(void)
{
    static const app_hooks_t hooks = {
        .start        = session_start,
        .stop         = session_stop,
        .card_export  = session_card_export,
        .card_reclaim = session_card_reclaim,
        .reboot       = NULL,                 // app_state falls back to esp_restart()
    };
    return &hooks;
}

bool session_active(void)
{
    return s_active;
}

void session_test_reset(void)
{
    memset(s_slots, 0, sizeof(s_slots));
    s_count = 0;
    s_active = false;
    s_card_export = NULL;
    s_card_reclaim = NULL;
}