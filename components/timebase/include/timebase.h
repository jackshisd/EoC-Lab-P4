#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// The master clock for the whole project.
//
//   Monotonic time   Microseconds since boot. Never goes backwards, restarts at 0 on reboot.
//                    Capture tasks stamp audio blocks and video frames with this.
//
//   Session time     Zero at the start of each recording. Monotonic stamps are converted
//                    onto this timeline when data is written, so all streams share one start.
//                    It is derived from the monotonic clock, so setting the wall clock never
//                    changes it.
//
//   Wall-clock time  Date and time (UTC). Only valid after a sync (BLE now, RTC later).
//                    Without it, recordings have no date, but sync between streams is
//                    unaffected.
//
// All functions are safe to call from any task.
//
// Later this component also holds the audio-sample-count to monotonic-time anchor pairs.

// ---- monotonic ----
int64_t timebase_now_us(void);                    // microseconds since boot

// ---- session ----
void    timebase_session_begin(void);             // mark time zero for a new session
void    timebase_session_end(void);               // session over; session time reads 0
bool    timebase_session_active(void);
int64_t timebase_session_us(void);                // microseconds since session_begin, or 0 if none

// Convert a monotonic stamp (from timebase_now_us) onto the session timeline.
// Stamps taken before the session began are negative. Returns 0 if no session is active.
int64_t timebase_to_session_us(int64_t mono_us);

// ---- wall clock (UTC) ----
// Set the wall clock from unix seconds. Returns false and ignores the value if it is
// implausible (before 2026-01-01 or after 2100-01-01). On success it also sets the system
// time, so FAT file timestamps are correct.
bool    timebase_set_wall_time(int64_t unix_sec);
bool    timebase_wall_valid(void);
bool    timebase_wall_time(int64_t *unix_sec);    // false if the wall clock was never set

// "2026-11-07 12:00:00Z", or "(time not set)". The buffer needs at least 24 bytes.
void    timebase_wall_string(char *buf, size_t len);