#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "esp_timer.h"
#include "timebase.h"

// A wall-clock value is accepted only between 2026-01-01 and 2100-01-01 (UTC).
#define MIN_PLAUSIBLE_UNIX_SEC  1767225600LL
#define MAX_PLAUSIBLE_UNIX_SEC  4102444800LL

// 64-bit values are not read atomically on this CPU, so the state below is protected
// by a short critical section.
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static bool    s_session_active;
static int64_t s_session_zero_us;     // monotonic time at session start
static bool    s_wall_valid;
static int64_t s_wall_offset_us;      // unix time in us minus monotonic time

// ---------------------------------------------------------------------------
int64_t timebase_now_us(void)
{
    return esp_timer_get_time();
}

// ---------------------------------------------------------------------------
void timebase_session_begin(void)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    s_session_zero_us = now;
    s_session_active = true;
    portEXIT_CRITICAL(&s_lock);
}

void timebase_session_end(void)
{
    portENTER_CRITICAL(&s_lock);
    s_session_active = false;
    portEXIT_CRITICAL(&s_lock);
}

bool timebase_session_active(void)
{
    portENTER_CRITICAL(&s_lock);
    bool active = s_session_active;
    portEXIT_CRITICAL(&s_lock);
    return active;
}

int64_t timebase_session_us(void)
{
    return timebase_to_session_us(esp_timer_get_time());
}

int64_t timebase_to_session_us(int64_t mono_us)
{
    portENTER_CRITICAL(&s_lock);
    bool active = s_session_active;
    int64_t zero = s_session_zero_us;
    portEXIT_CRITICAL(&s_lock);

    return active ? (mono_us - zero) : 0;
}

// ---------------------------------------------------------------------------
bool timebase_set_wall_time(int64_t unix_sec)
{
    if (unix_sec < MIN_PLAUSIBLE_UNIX_SEC || unix_sec >= MAX_PLAUSIBLE_UNIX_SEC) {
        return false;
    }

    int64_t offset = unix_sec * 1000000LL - esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    s_wall_offset_us = offset;
    s_wall_valid = true;
    portEXIT_CRITICAL(&s_lock);

    // System time, so FAT file timestamps are correct. Done outside the critical section.
    struct timeval tv = { .tv_sec = (time_t)unix_sec, .tv_usec = 0 };
    settimeofday(&tv, NULL);
    return true;
}

bool timebase_wall_valid(void)
{
    portENTER_CRITICAL(&s_lock);
    bool valid = s_wall_valid;
    portEXIT_CRITICAL(&s_lock);
    return valid;
}

bool timebase_wall_time(int64_t *unix_sec)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    bool valid = s_wall_valid;
    int64_t offset = s_wall_offset_us;
    portEXIT_CRITICAL(&s_lock);

    if (!valid) {
        return false;
    }
    if (unix_sec) {
        *unix_sec = (now + offset) / 1000000LL;
    }
    return true;
}

void timebase_wall_string(char *buf, size_t len)
{
    if (!buf || len == 0) {
        return;
    }

    int64_t sec;
    if (!timebase_wall_time(&sec)) {
        snprintf(buf, len, "(time not set)");
        return;
    }

    time_t t = (time_t)sec;
    struct tm tm;
    gmtime_r(&t, &tm);
    snprintf(buf, len, "%04d-%02d-%02d %02d:%02d:%02dZ",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec);
}