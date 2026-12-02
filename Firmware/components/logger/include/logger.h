#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// Event log.
//
// Every call prints to the console and also formats one timestamped line into a small RAM
// ring buffer. A low-priority background task delivers buffered lines to the "sink", a function
// that storage attaches once the SD card is mounted (it appends the line to rec_event.txt).
//
//   - Callers never wait for the SD card, so capture tasks can log safely.
//   - With no sink attached (before the card is mounted, or while a USB host owns it), lines
//     wait in RAM and are delivered when a sink is attached again.
//   - If the buffer fills, the oldest lines are dropped. One "log lines dropped: N" line is
//     delivered before the next lines, so the file shows that something is missing.
//
// Line format (no newline at the end):
//   t=00:12:34.567 [2026-11-07 12:00:00Z] state=REC paused=0 message
// The [wall time] part appears only after the wall clock is set. The context part (state and
// so on) appears only if a context function is registered.
//
// Not for use from interrupt handlers.

#define LOGGER_LINE_MAX    160    // longest delivered line, including the timestamp
#define LOGGER_RING_LINES  64     // lines held in RAM

// Called from the logger task for each line (no newline). It must not call the logger.
// It is also called with line == NULL when the buffer has just been emptied, and at least every
// 500 ms while it is attached: a chance to push buffered data out (for a file, flush and sync).
typedef void (*logger_sink_fn)(const char *line);

// Writes a short description of the current state into buf (for example "state=REC paused=0").
// Called while a line is being formatted, so it must be fast and must not call the logger.
typedef void (*logger_context_fn)(char *buf, size_t len);

// Start the logger task. Call once, first thing in app_main. Safe to call twice.
void logger_init(void);

// Attach or detach the sink (NULL detaches). Detaching waits for any delivery in progress.
// Attaching starts delivery of everything buffered so far.
void logger_set_sink(logger_sink_fn fn);

// Register a context function (NULL removes it).
void logger_set_context(logger_context_fn fn);

// Log one event.
void logger_event(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// Log an error code: prints it with err_report() and adds a line such as
// "E207 SD write error [R] - detail".
void logger_error(int code, const char *detail);

// Log why the chip rebooted, and raise E101 to E103 for abnormal resets.
void logger_boot_reason(void);

// Wait until every buffered line has been delivered to the sink. Storage calls this before
// unmounting the card. Returns false if it times out, including when lines are waiting and
// no sink is attached.
bool logger_flush(uint32_t timeout_ms);

// Lines waiting in RAM, and lines dropped but not yet reported to a sink.
size_t   logger_pending_count(void);
uint32_t logger_dropped_count(void);