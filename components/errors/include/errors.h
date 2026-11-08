#pragma once

#include <stddef.h>

// Error code system. Codes are E<category digit><two-digit item>, for example E207.
//
// ERR_LIST below is the single source of truth: it generates the enum and the lookup
// table. Descriptions and recovery actions live in docs/EoC_Recorder_P4_Firmware_Design.md.
//
// Severity:
//   ERR_SEV_INFO         log only
//   ERR_SEV_WARN         keep going, show "!" on the OLED, log
//   ERR_SEV_RECOVERABLE  auto-recover, possibly dropping data, then continue
//   ERR_SEV_FATAL        go to the ERROR state (through the stop sequence if recording)
//
// Codes whose severity depends on the situation (E206 low or full card, E804 over-temperature,
// E903 out of memory) carry the lower severity here. The caller escalates to fatal when needed.
//
// Rules:
//   - Never reuse a retired number.
//   - The short text is shown on the OLED, so keep it to 16 characters or fewer.
//   - Errors in ACT or PAU never change the pause flag.

typedef enum {
    ERR_SEV_INFO,
    ERR_SEV_WARN,
    ERR_SEV_RECOVERABLE,
    ERR_SEV_FATAL,
} err_severity_t;

//   number, ID, OLED text (max 16 chars), severity
#define ERR_LIST(X) \
    /* E1xx System / boot */ \
    X(101, RESET_PANIC,             "Reset: panic",      ERR_SEV_WARN) \
    X(102, RESET_WATCHDOG,          "Reset: watchdog",   ERR_SEV_WARN) \
    X(103, RESET_BROWNOUT,          "Reset: brownout",   ERR_SEV_WARN) \
    X(104, RESET_OTHER,             "Reset: other",      ERR_SEV_INFO) \
    X(110, PSRAM_INIT_FAILED,       "PSRAM failed",      ERR_SEV_FATAL) \
    X(111, CONFIG_CORRUPT,          "Config corrupt",    ERR_SEV_WARN) \
    X(112, SELF_TEST_FAILED,        "Self-test failed",  ERR_SEV_FATAL) \
    /* E2xx Storage */ \
    X(201, NO_SD_CARD,              "No SD card",        ERR_SEV_WARN) \
    X(202, SD_INIT_FAILED,          "SD init failed",    ERR_SEV_RECOVERABLE) \
    X(203, SD_MOUNT_FAILED,         "SD mount failed",   ERR_SEV_WARN) \
    X(204, SD_NOT_READY,            "SD not ready",      ERR_SEV_RECOVERABLE) \
    X(205, CARD_REMOVED,            "Card removed",      ERR_SEV_FATAL) \
    X(206, SD_LOW_OR_FULL,          "SD low or full",    ERR_SEV_WARN) \
    X(207, SD_WRITE_ERROR,          "SD write error",    ERR_SEV_RECOVERABLE) \
    X(208, FILE_OPEN_FAILED,        "File open failed",  ERR_SEV_RECOVERABLE) \
    X(209, SLOW_WRITE,              "Slow SD write",     ERR_SEV_WARN) \
    X(210, FS_ERRORS_FOUND,         "Filesystem errs",   ERR_SEV_WARN) \
    X(211, FILENAME_COLLISION,      "Filename in use",   ERR_SEV_RECOVERABLE) \
    X(212, CARD_WRITE_PROTECTED,    "Card locked",       ERR_SEV_WARN) \
    X(213, FINALIZE_FAILED,         "Finalize failed",   ERR_SEV_WARN) \
    /* E3xx Audio */ \
    X(301, CONTACT_CODEC_NOT_FOUND, "Codec not found",   ERR_SEV_FATAL) \
    X(302, CODEC_RETRY,             "Codec retry",       ERR_SEV_INFO) \
    X(303, AUDIO_START_FAILED,      "Audio start fail",  ERR_SEV_RECOVERABLE) \
    X(304, AUDIO_READ_FAILED,       "Audio read fail",   ERR_SEV_RECOVERABLE) \
    X(305, AUDIO_DMA_OVERRUN,       "Audio overrun",     ERR_SEV_RECOVERABLE) \
    X(306, AUDIO_STALLED,           "Audio stalled",     ERR_SEV_RECOVERABLE) \
    X(307, CHANNEL_DEAD,            "Channel dead",      ERR_SEV_WARN) \
    X(308, CHANNEL_CLIPPING,        "Channel clipping",  ERR_SEV_WARN) \
    X(309, CHANNEL_SLIP,            "Channel slip",      ERR_SEV_RECOVERABLE) \
    X(310, AUDIO_ALLOC_FAILED,      "Audio alloc fail",  ERR_SEV_RECOVERABLE) \
    X(311, CONTACT_CODEC_LOST,      "Codec lost",        ERR_SEV_RECOVERABLE) \
    X(312, STREAM_DRIFT,            "Stream drift",      ERR_SEV_WARN) \
    X(313, CONTACT_POWER_FAULT,     "Contact pwr err", ERR_SEV_RECOVERABLE) \
    /* E4xx Video */ \
    X(401, CAMERA_NOT_FOUND,        "Camera not found",  ERR_SEV_WARN) \
    X(402, CAMERA_START_FAILED,     "Cam start failed", ERR_SEV_RECOVERABLE) \
    X(403, FRAME_TIMEOUT,           "Frame timeout",     ERR_SEV_RECOVERABLE) \
    X(404, ENCODER_ERROR,           "Encoder error",     ERR_SEV_RECOVERABLE) \
    X(405, VIDEO_BUFFER_OVERRUN,    "Video overrun",     ERR_SEV_RECOVERABLE) \
    X(406, BLANK_FRAME_FAULT,       "Blank frame err", ERR_SEV_RECOVERABLE) \
    /* E5xx Connectivity */ \
    X(501, RADIO_INIT_FAILED,       "Radio init fail",   ERR_SEV_WARN) \
    X(502, RADIO_LOST,              "Radio lost",        ERR_SEV_WARN) \
    X(503, BAD_BLE_COMMAND,         "Bad BLE command",   ERR_SEV_INFO) \
    X(504, TIME_SYNC_INVALID,       "Bad time sync",     ERR_SEV_WARN) \
    X(505, USB_INIT_FAILED,         "USB init failed",   ERR_SEV_WARN) \
    X(506, USB_HANDOFF_TIMEOUT,     "USB handoff time",  ERR_SEV_RECOVERABLE) \
    X(507, USB_RECOVERY_TOGGLE,     "USB recovery",      ERR_SEV_INFO) \
    X(508, RECORD_BLOCKED_BY_USB,   "Eject to record",   ERR_SEV_INFO) \
    /* E6xx Input / display / clock */ \
    X(601, RTC_NOT_FOUND,           "RTC not found",     ERR_SEV_WARN) \
    X(602, TIME_NOT_VALID,          "Time not set",      ERR_SEV_WARN) \
    X(610, OLED_INIT_FAILED,        "OLED init failed",  ERR_SEV_WARN) \
    X(611, OLED_UPDATE_FAILED,      "OLED update fail",  ERR_SEV_WARN) \
    X(620, BUTTON_STUCK,            "Button stuck",      ERR_SEV_WARN) \
    X(621, INPUT_QUEUE_FULL,        "Input queue full",  ERR_SEV_WARN) \
    /* E7xx Pipeline / runtime */ \
    X(701, RING_BUFFER_OVERRUN,     "Buffer overrun",    ERR_SEV_RECOVERABLE) \
    X(702, REPEATED_OVERRUNS,       "Repeat overruns", ERR_SEV_WARN) \
    X(703, TASK_STALL,              "Task stall",        ERR_SEV_RECOVERABLE) \
    X(704, RESTART_LIMIT,           "Restart limit",     ERR_SEV_FATAL) \
    X(705, TIMESTAMP_DISCONT,       "Timestamp jump",    ERR_SEV_WARN) \
    X(706, AV_SYNC_DRIFT,           "A/V sync drift",    ERR_SEV_WARN) \
    X(707, MUXER_ERROR,             "Muxer error",       ERR_SEV_RECOVERABLE) \
    X(708, PAUSE_GATE_FAULT,        "Pause gate fault",  ERR_SEV_WARN) \
    /* E8xx Power */ \
    X(801, SUPPLY_DIP,              "Supply dip",        ERR_SEV_WARN) \
    X(802, LOW_BATTERY,             "Low battery",       ERR_SEV_WARN) \
    X(803, CRITICAL_BATTERY,        "Critical battery",  ERR_SEV_FATAL) \
    X(804, OVER_TEMPERATURE,        "Over temperature",  ERR_SEV_WARN) \
    /* E9xx Internal firmware */ \
    X(901, INVALID_TRANSITION,      "Invalid event",     ERR_SEV_WARN) \
    X(902, UNHANDLED_FAULT,         "Unhandled fault",   ERR_SEV_FATAL) \
    X(903, OUT_OF_MEMORY,           "Out of memory",     ERR_SEV_RECOVERABLE) \
    X(904, TASK_CREATE_FAILED,      "Task create fail",  ERR_SEV_FATAL)

typedef enum {
    ERR_NONE = 0,
#define X(num, id, text, sev) ERR_##id = num,
    ERR_LIST(X)
#undef X
} err_code_t;

// Longest OLED text allowed, in characters.
#define ERR_TEXT_MAX_LEN  16

// True if the code exists in the table.
int  err_is_known(int code);

// Short text for the OLED, or "Unknown error".
const char    *err_name(int code);

// Severity of a code. Unknown codes are treated as warnings.
err_severity_t err_severity(int code);
char           err_severity_char(int code);    // 'I', 'W', 'R' or 'F'

// Category from the first digit: 1 System, 2 Storage, 3 Audio, 4 Video, 5 Connectivity,
// 6 Input/display/clock, 7 Pipeline, 8 Power, 9 Internal.
int         err_category(int code);
const char *err_category_name(int code);

// Print one error line on the console at a level that matches the severity.
// Use logger_error() instead where possible: it calls this and also feeds the event log.
void err_report(int code, const char *detail);

// Number of entries in the table.
size_t err_table_count(void);

// Checks the table: duplicate codes, text longer than ERR_TEXT_MAX_LEN, codes outside
// 100..999. Prints each problem and returns how many it found (0 means the table is good).
int err_table_selftest(void);