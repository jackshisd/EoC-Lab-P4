#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "app_state.h"

// Start and stop sequencing for a recording.
//
// Components that take part in a recording each register one "stage". When app_state asks
// for a start, the stages start in registration order. If one fails, the stages that already
// started are stopped in reverse order, and the failing stage's error code is returned. When
// app_state asks for a stop, the stages stop in reverse order and every one is tried even if an
// earlier one fails. The first error code seen is returned, so app_state can show a warning.
//
// Register stages in this order (stop runs it backwards, so capture stops before files close):
//   1. storage   open the session files
//   2. audio     start the microphone and contact capture
//   3. video     start the camera and encoder
//
// A stage that is optional (video, unless REQUIRE_VIDEO is set) should log its own failure
// and return 0, so the recording goes ahead without it.
//
// Stage start and stop run on the app_state task. Register all stages once at boot, before
// the first recording. The stage's name must stay valid, so use a string literal.
//
// Not covered yet: rolling a recording to a new segment after a stall (comes with the
// watchdog and the writer).

typedef struct {
    const char *name;
    int (*start)(void);     // returns 0 or an error code (ERR_xxx)
    int (*stop)(void);      // returns 0 or an error code. Called only for a stage that started
} session_stage_t;

#define SESSION_MAX_STAGES  8

// Add a stage. ESP_ERR_NO_MEM when the list is full, ESP_ERR_INVALID_STATE during a session.
esp_err_t session_register_stage(const session_stage_t *stage);

// Storage registers these to hand the SD card to a USB host and take it back. Without them,
// the card hooks do nothing and succeed.
esp_err_t session_register_card_ops(int (*card_export)(void), int (*card_reclaim)(void));

// The hooks to pass to app_state_init().
const app_hooks_t *session_hooks(void);

// True between a successful start and the next stop.
bool session_active(void);

// Test only: remove every stage and card op.
void session_test_reset(void);