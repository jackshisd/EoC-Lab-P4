#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

// The state machine. One task owns the state; everything else posts events and reads a
// status snapshot. Nothing else changes state.
//
// States
//   BOOT       peripherals starting ("warming up"). Button and command events are held, up to 4,
//              and applied in order once EVT_BOOT_DONE arrives. Faults and USB events act at once.
//   IDLE       not recording. The card belongs to the firmware, or to a USB host (usb_host).
//   STARTING   opening files, starting capture (inside the start hook).
//   RECORDING  capturing. "paused" is a flag inside RECORDING: capture keeps running but all
//              audio is silence and video is black. Timestamps never stop.
//   STOPPING   closing files (inside the stop hook).
//   ERROR      fatal fault. A long press reboots.
//
// Inputs
//   Long press   IDLE: start (refused while a USB host holds the card, E508)
//                RECORDING: stop      ERROR: reboot
//   Short press  (privacy button) RECORDING: toggle pause. IDLE: arm or clear the pause that the
//                next recording starts with. Ignored elsewhere.
//   EVT_PAUSE / EVT_RESUME are explicit and idempotent (for BLE). In IDLE they arm or clear a
//   pause that the next recording starts with.
//
// USB (see design doc section 16)
//   EVT_USB_ATTACHED   a host enumerated the device. In IDLE the card is exported to the host.
//                      While RECORDING it is exported after the session stops.
//   EVT_USB_DETACHED / EVT_USB_EJECTED   the host let go. In IDLE the card is reclaimed.
//
// Events are handled one at a time, in order. Hooks run on the state machine task, so a slow
// hook delays later events, which wait in the queue. Never call app_post_event from a hook
// and then wait for it.

typedef enum {
    APP_BOOT,
    APP_IDLE,
    APP_STARTING,
    APP_RECORDING,
    APP_STOPPING,
    APP_ERROR,
} app_state_t;

typedef enum {
    EVT_BOOT_DONE = 1,
    EVT_LONG_PRESS,
    EVT_SHORT_PRESS,
    EVT_START,          // explicit start (BLE)
    EVT_STOP,           // explicit stop (BLE)
    EVT_PAUSE,
    EVT_RESUME,
    EVT_FAULT,          // arg = error code (ERR_xxx)
    EVT_USB_ATTACHED,
    EVT_USB_DETACHED,
    EVT_USB_EJECTED,
} app_evt_t;

// Work the state machine asks other components to do. Each returns 0 on success or an error
// code (ERR_xxx). Any hook may be NULL, which counts as success.
typedef struct {
    int  (*start)(void);          // open files and start capture
    int  (*stop)(void);           // finish and close files
    int  (*card_export)(void);    // unmount the filesystem and give the card to the USB host
    int  (*card_reclaim)(void);   // take the card back and remount the filesystem
    void (*reboot)(void);         // NULL means esp_restart()
} app_hooks_t;

typedef struct {
    app_state_t state;
    bool        paused;             // pause is active (RECORDING), or armed for the next recording (IDLE)
    bool        warning;            // show the "!" marker
    bool        usb_host;           // a USB host holds the card
    int         err_code;           // most recent error shown, 0 if none
    uint32_t    session_count;     // recordings started since boot
    int64_t     rec_start_us;       // monotonic time recording started, 0 if not recording
    int64_t     rec_elapsed_us;     // time since recording started
    int64_t     blocked_until_us;   // monotonic time until which the "eject to record" notice shows
    int64_t     saved_until_us;     // monotonic time until which the "saved" screen shows
    int64_t     last_rec_us;        // length of the last recording
} app_status_t;

// Create the queue and the state machine task. hooks must stay valid for the program's life.
esp_err_t app_state_init(const app_hooks_t *hooks);

// Post an event from any task. Never blocks. If the queue is full, ordinary events are dropped
// (E621). STOP, long press, fault and boot-done are critical: the oldest queued event is
// dropped to make room.
esp_err_t app_post_event(app_evt_t evt, int32_t arg);

// Copy of the current status. Safe from any task.
void app_get_status(app_status_t *out);

// True while audio must be written as silence and video as black frames. One atomic read,
// for the capture tasks to call once per block or frame.
bool gate_is_paused(void);

// Wait until every posted event has been handled. Returns false on timeout.
bool app_flush(uint32_t timeout_ms);

const char *app_state_name(app_state_t s);
const char *app_event_name(app_evt_t e);

// Test only: return to BOOT with everything cleared. Call after app_flush().
void app_state_test_reset(void);