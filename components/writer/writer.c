#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "writer.h"
#include "media_buffer.h"
#include "storage.h"
#include "session.h"
#include "app_state.h"
#include "errors.h"
#include "logger.h"
#include "timebase.h"

#define STAGE_MIC_BYTES       (32 * 1024)
#define STAGE_CONTACT_BYTES   (32 * 1024)
#define STAGE_VIDEO_BYTES     (64 * 1024)
#define STAGE_TIME_BYTES      (4 * 1024)

#define TASK_STACK            8192
#define TASK_PRIO             6
#define SYNC_INTERVAL_US      1000000LL
#define ANCHOR_INTERVAL_US    1000000LL
#define IDLE_POLL_MS          5
#define MAX_CHUNKS_PER_PASS   8
#define DRAIN_TIMEOUT_US      (5 * 1000000LL)
#define SLOW_WRITE_US         100000LL
#define VERY_SLOW_WRITE_US    500000LL
#define MAX_CONSEC_FAILS      3

typedef enum { W_IDLE, W_RUNNING, W_DRAINING, W_DRAINED } wstate_t;

typedef struct {
    FILE    *f;
    bool     open;
    bool     failed;            // a write failed; further data for this file is discarded
    uint8_t *stage;             // staging block, internal DMA-capable RAM
    size_t   stage_cap;
    size_t   stage_len;
    uint64_t bytes;             // payload bytes accepted so far
    bool     blanked;           // pause gate state of the previous chunk
    int64_t  last_anchor_us;
    uint32_t frames;            // video frames written
    char     path[72];
} wfile_t;

static const char TAG_CHAR[STREAM_COUNT] = { 'M', 'C', 'V' };

static writer_config_t   s_cfg;
static wfile_t           s_f[STREAM_COUNT];
static wfile_t           s_time;
static writer_stats_t    s_stats;
static atomic_int        s_state = W_IDLE;
static atomic_uint       s_test_stall_ms;
static SemaphoreHandle_t s_lock;               // held by the task while it works on the files
static int               s_consec_fails;
static bool              s_fault_write_sent;
static bool              s_fault_card_sent;
static bool              s_fault_slow_sent;
static uint32_t          s_last_dropped[STREAM_COUNT];

// ---------------------------------------------------------------------------
// Staged file writes
// ---------------------------------------------------------------------------
static void write_failed(wfile_t *w)
{
    w->failed = true;
    w->stage_len = 0;
    s_stats.write_failures++;
    s_consec_fails++;
    logger_event("writer: a write to %s failed", w->path);

    if (!s_fault_write_sent) {
        s_fault_write_sent = true;
        app_post_event(EVT_FAULT, ERR_SD_WRITE_ERROR);
    }
    if (s_consec_fails >= MAX_CONSEC_FAILS && !s_fault_card_sent) {
        s_fault_card_sent = true;
        app_post_event(EVT_FAULT, ERR_CARD_REMOVED);      // writes keep failing: treat as fatal
    }
}

static bool flush_file(wfile_t *w)
{
    if (!w->open || w->failed || w->stage_len == 0) {
        return !w->failed;
    }

    int64_t t0 = timebase_now_us();
    size_t n = fwrite(w->stage, 1, w->stage_len, w->f);
    if (n != w->stage_len) {                               // retry the rest once
        n += fwrite(w->stage + n, 1, w->stage_len - n, w->f);
    }
    int64_t dt = timebase_now_us() - t0;

    if (n != w->stage_len) {
        write_failed(w);
        return false;
    }
    w->stage_len = 0;
    s_consec_fails = 0;

    int32_t ms = (int32_t)(dt / 1000);
    if (ms > s_stats.max_write_ms) {
        s_stats.max_write_ms = ms;
    }
    if (dt > SLOW_WRITE_US) {
        s_stats.slow_writes++;
    }
    if (dt > VERY_SLOW_WRITE_US && !s_fault_slow_sent) {
        s_fault_slow_sent = true;                          // at most once a second (cleared by the sync)
        app_post_event(EVT_FAULT, ERR_SLOW_WRITE);
    }
    return true;
}

static bool stage_append(wfile_t *w, const void *data, size_t len)
{
    if (!w->open || w->failed) {
        return false;
    }
    const uint8_t *p = (const uint8_t *)data;
    while (len > 0) {
        size_t room = w->stage_cap - w->stage_len;
        size_t n = (len < room) ? len : room;
        memcpy(w->stage + w->stage_len, p, n);
        w->stage_len += n;
        p += n;
        len -= n;
        if (w->stage_len == w->stage_cap && !flush_file(w)) {
            return false;
        }
    }
    return true;
}

static void time_printf(const char *fmt, ...)
{
    char line[160];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return;
    }
    if (n >= (int)sizeof(line)) {               // too long: cut it, but keep the line ending
        n = (int)sizeof(line) - 1;
        line[n - 1] = '\n';
    }
    stage_append(&s_time, line, (size_t)n);
}

static void write_silence(wfile_t *w, uint32_t bytes)
{
    static const uint8_t zeros[1024];
    while (bytes > 0) {
        size_t n = (bytes < sizeof(zeros)) ? bytes : sizeof(zeros);
        if (!stage_append(w, zeros, n)) {
            return;
        }
        w->bytes += n;
        bytes -= (uint32_t)n;
    }
}

// ---------------------------------------------------------------------------
// WAV
// ---------------------------------------------------------------------------
static void put16(uint8_t *p, uint16_t v) { p[0] = v & 0xFF; p[1] = v >> 8; }
static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

static void wav_header(uint8_t h[44], uint32_t rate, uint16_t ch, uint16_t bits, uint32_t data_bytes, bool unknown)
{
    uint32_t riff = unknown ? 0xFFFFFFFFu : (36u + data_bytes);
    uint32_t data = unknown ? 0xFFFFFFFFu : data_bytes;
    memcpy(h + 0, "RIFF", 4);
    put32(h + 4, riff);
    memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, 16);
    put16(h + 20, 1);                                      // PCM
    put16(h + 22, ch);
    put32(h + 24, rate);
    put32(h + 28, rate * ch * (bits / 8));
    put16(h + 32, (uint16_t)(ch * (bits / 8)));
    put16(h + 34, bits);
    memcpy(h + 36, "data", 4);
    put32(h + 40, data);
}

// ---------------------------------------------------------------------------
// Opening and closing files
// ---------------------------------------------------------------------------
static bool open_file(wfile_t *w, const char *suffix)
{
    storage_session_path(storage_session_id(), suffix, w->path, sizeof(w->path));
    w->f = fopen(w->path, "wb");
    if (w->f == NULL) {
        logger_error(ERR_FILE_OPEN_FAILED, w->path);
        return false;
    }
    setvbuf(w->f, NULL, _IONBF, 0);                        // our staging block is the buffer
    storage_note_file_open();
    w->open = true;
    w->failed = false;
    w->stage_len = 0;
    w->bytes = 0;
    w->blanked = false;
    w->last_anchor_us = 0;
    w->frames = 0;
    return true;
}

static bool open_wav(wfile_t *w, const char *suffix, uint8_t channels, uint8_t bits)
{
    if (!open_file(w, suffix)) {
        return false;
    }
    uint8_t h[44];
    wav_header(h, s_cfg.sample_rate_hz, channels, bits, 0, true);
    return fwrite(h, 1, sizeof(h), w->f) == sizeof(h);
}

static bool finish_file(wfile_t *w, bool is_wav, uint8_t channels, uint8_t bits)
{
    if (!w->open) {
        return true;
    }
    bool ok = flush_file(w) || w->failed;                  // a failed file is closed, but reported below
    ok = ok && !w->failed;

    if (is_wav && !w->failed) {
        uint64_t data = (w->bytes > 0xFFFFFFF0ull) ? 0xFFFFFFF0ull : w->bytes;
        uint8_t h[44];
        wav_header(h, s_cfg.sample_rate_hz, channels, bits, (uint32_t)data, false);
        ok = ok && (fseek(w->f, 0, SEEK_SET) == 0) && (fwrite(h, 1, sizeof(h), w->f) == sizeof(h));
    }
    fsync(fileno(w->f));
    fclose(w->f);
    w->f = NULL;
    w->open = false;
    storage_note_file_close();
    return ok;
}

// ---------------------------------------------------------------------------
// Handling one chunk
// ---------------------------------------------------------------------------
static void handle_chunk(stream_id_t sid, const media_chunk_t *c)
{
    wfile_t *w = &s_f[sid];

    // The video file is created at the first keyframe, so a stream always starts decodable
    if (sid == STREAM_VIDEO && !w->open && !w->failed) {
        if (!(c->flags & MB_FLAG_KEYFRAME)) {
            s_stats.video_skipped++;
            return;
        }
        if (!open_file(w, "VID.264")) {
            w->failed = true;
            app_post_event(EVT_FAULT, ERR_FILE_OPEN_FAILED);
            return;
        }
    }
    if (!w->open || w->failed) {
        s_stats.discarded[sid]++;
        return;
    }

    int64_t ts = timebase_to_session_us(c->t_us);
    char tag = TAG_CHAR[sid];

    if (c->lost_bytes > 0 && sid != STREAM_VIDEO) {
        time_printf("G %c %llu %u\n", tag, (unsigned long long)w->bytes, (unsigned)c->lost_bytes);
        write_silence(w, c->lost_bytes);                   // keeps the file aligned with the timeline
    }

    bool blanked = (c->flags & MB_FLAG_BLANKED) != 0;
    if (blanked != w->blanked) {
        time_printf("B %c %llu %lld %d\n", tag, (unsigned long long)w->bytes, (long long)ts, blanked ? 1 : 0);
        w->blanked = blanked;
    }

    if (sid == STREAM_VIDEO) {
        time_printf("V %u %lld %llu %d\n", (unsigned)w->frames, (long long)ts,
                    (unsigned long long)w->bytes, (c->flags & MB_FLAG_KEYFRAME) ? 1 : 0);
        w->frames++;
    } else if (w->bytes == 0 || (ts - w->last_anchor_us) >= ANCHOR_INTERVAL_US) {
        time_printf("A %c %llu %lld\n", tag, (unsigned long long)w->bytes, (long long)ts);
        w->last_anchor_us = ts;
    }

    if (stage_append(w, c->data, c->len)) {
        w->bytes += c->len;
        s_stats.bytes[sid] += c->len;
        s_stats.chunks[sid]++;
    }
}

// One round over the buffers: audio first, then video, a few chunks each so none starves.
static bool drain_pass(void)
{
    static const stream_id_t order[] = { STREAM_CONTACT, STREAM_MIC, STREAM_VIDEO };
    bool did = false;

    for (size_t i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
        for (int n = 0; n < MAX_CHUNKS_PER_PASS; n++) {
            media_chunk_t c;
            if (!media_buffer_pop(order[i], &c, 0)) {
                break;
            }
            handle_chunk(order[i], &c);
            media_buffer_release(order[i], &c);
            did = true;
        }
    }
    return did;
}

// Once a second: push everything to the card, and report buffer overruns.
static void periodic(void)
{
    for (int i = 0; i < STREAM_COUNT; i++) {
        flush_file(&s_f[i]);
        if (s_f[i].open && !s_f[i].failed) {
            fsync(fileno(s_f[i].f));
        }
    }
    flush_file(&s_time);
    if (s_time.open && !s_time.failed) {
        fsync(fileno(s_time.f));
    }
    s_fault_slow_sent = false;

    for (int i = 0; i < STREAM_COUNT; i++) {
        media_buffer_stats_t st;
        media_buffer_get_stats((stream_id_t)i, &st);
        if (st.dropped_chunks > s_last_dropped[i]) {
            logger_event("writer: %c buffer has dropped %u chunks (%llu bytes), %u frames skipped for a keyframe",
                         TAG_CHAR[i], (unsigned)st.dropped_chunks,
                         (unsigned long long)st.dropped_bytes, (unsigned)st.resync_skipped);
            app_post_event(EVT_FAULT, (i == STREAM_VIDEO) ? ERR_VIDEO_BUFFER_OVERRUN : ERR_RING_BUFFER_OVERRUN);
            s_last_dropped[i] = st.dropped_chunks;
        }
    }
}

// ---------------------------------------------------------------------------
// The task
// ---------------------------------------------------------------------------
static void writer_task(void *arg)
{
    (void)arg;
    int64_t last_sync = 0;

    while (1) {
        wstate_t st = (wstate_t)atomic_load(&s_state);
        if (st != W_RUNNING && st != W_DRAINING) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        uint32_t stall = atomic_exchange(&s_test_stall_ms, 0);
        if (stall > 0) {
            vTaskDelay(pdMS_TO_TICKS(stall));              // imitates an SD card that stops answering
        }

        xSemaphoreTake(s_lock, portMAX_DELAY);
        bool did = false;
        st = (wstate_t)atomic_load(&s_state);
        if (st == W_RUNNING || st == W_DRAINING) {
            did = drain_pass();

            int64_t now = timebase_now_us();
            if (now - last_sync >= SYNC_INTERVAL_US) {
                periodic();
                last_sync = now;
            }
            if (!did && st == W_DRAINING) {
                atomic_store(&s_state, W_DRAINED);         // every buffer is empty
            }
        }
        xSemaphoreGive(s_lock);

        if (!did) {
            vTaskDelay(pdMS_TO_TICKS(IDLE_POLL_MS));
        }
    }
}

// ---------------------------------------------------------------------------
// Session stage
// ---------------------------------------------------------------------------
static void close_all_quietly(void)
{
    for (int i = 0; i < STREAM_COUNT; i++) {
        if (s_f[i].open) {
            fclose(s_f[i].f);
            s_f[i].f = NULL;
            s_f[i].open = false;
            storage_note_file_close();
        }
    }
    if (s_time.open) {
        fclose(s_time.f);
        s_time.f = NULL;
        s_time.open = false;
        storage_note_file_close();
    }
}

static int stage_start(void)
{
    if (atomic_load(&s_state) != W_IDLE) {
        return ERR_INVALID_TRANSITION;
    }
    uint32_t id = storage_session_id();
    if (id == 0 || storage_owner() != CARD_FIRMWARE) {
        return ERR_SD_NOT_READY;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);

    media_buffer_reset();
    memset(&s_stats, 0, sizeof(s_stats));
    memset(s_last_dropped, 0, sizeof(s_last_dropped));
    s_consec_fails = 0;
    s_fault_write_sent = false;
    s_fault_card_sent = false;
    s_fault_slow_sent = false;

    int code = 0;
    if (!open_wav(&s_f[STREAM_MIC], "MIC.WAV", s_cfg.mic_channels, s_cfg.mic_bits) ||
        !open_wav(&s_f[STREAM_CONTACT], "CT.WAV", s_cfg.contact_channels, s_cfg.contact_bits) ||
        !open_file(&s_time, "TIME.TXT")) {
        code = ERR_FILE_OPEN_FAILED;
        close_all_quietly();
    }
    s_f[STREAM_VIDEO].open = false;                        // opened at the first keyframe
    s_f[STREAM_VIDEO].failed = false;

    if (code == 0) {
        time_printf("# EoC recorder timing file, session %06u\n", (unsigned)id);
        time_printf("# mic: %u Hz, %u ch, %u bit WAV; contact: %u ch, %u bit WAV; video: raw H.264\n",
                    (unsigned)s_cfg.sample_rate_hz, s_cfg.mic_channels, s_cfg.mic_bits,
                    s_cfg.contact_channels, s_cfg.contact_bits);
        time_printf("# times are microseconds on the session timeline, offsets are bytes of file data\n");
        time_printf("# V frame time offset keyframe | A stream offset time | G stream offset lost_bytes | B stream offset time 1=blanked\n");
        atomic_store(&s_state, W_RUNNING);
    }
    xSemaphoreGive(s_lock);

    if (code == 0) {
        logger_event("writer: recording to %06u_*", (unsigned)id);
    }
    return code;
}

static int stage_stop(void)
{
    if (atomic_load(&s_state) == W_IDLE) {
        return 0;
    }
    int code = 0;

    // The capture stages have already stopped. Let the task empty the buffers.
    atomic_store(&s_state, W_DRAINING);
    int64_t deadline = timebase_now_us() + DRAIN_TIMEOUT_US;
    while (atomic_load(&s_state) != W_DRAINED && timebase_now_us() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (atomic_load(&s_state) != W_DRAINED) {
        logger_error(ERR_FINALIZE_FAILED, "the writer did not empty its buffers in time");
        code = ERR_FINALIZE_FAILED;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);                 // the task is between passes now
    atomic_store(&s_state, W_IDLE);

    time_printf("# end\n");
    bool ok = finish_file(&s_f[STREAM_MIC], true, s_cfg.mic_channels, s_cfg.mic_bits);
    ok = finish_file(&s_f[STREAM_CONTACT], true, s_cfg.contact_channels, s_cfg.contact_bits) && ok;
    ok = finish_file(&s_f[STREAM_VIDEO], false, 0, 0) && ok;
    ok = finish_file(&s_time, false, 0, 0) && ok;
    if (!ok && code == 0) {
        logger_error(ERR_FINALIZE_FAILED, "a file could not be finalized");
        code = ERR_FINALIZE_FAILED;
    }

    writer_stats_t s = s_stats;
    xSemaphoreGive(s_lock);

    logger_event("writer: stopped. mic %llu B, contact %llu B, video %llu B in %u frames",
                 (unsigned long long)s.bytes[STREAM_MIC], (unsigned long long)s.bytes[STREAM_CONTACT],
                 (unsigned long long)s.bytes[STREAM_VIDEO], (unsigned)s.chunks[STREAM_VIDEO]);
    logger_event("writer: slowest write %d ms, writes over 100 ms: %u, failures: %u",
                 (int)s.max_write_ms, (unsigned)s.slow_writes, (unsigned)s.write_failures);
    return code;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
static uint8_t *alloc_stage(size_t bytes)
{
    return (uint8_t *)heap_caps_aligned_alloc(64, bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

esp_err_t writer_init(const writer_config_t *cfg)
{
    if (s_lock != NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    writer_config_t def = WRITER_CONFIG_DEFAULT();
    s_cfg = cfg ? *cfg : def;

    esp_err_t err = media_buffer_init(NULL);               // default sizes, if nobody did it yet
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    memset(s_f, 0, sizeof(s_f));
    memset(&s_time, 0, sizeof(s_time));
    s_f[STREAM_MIC].stage_cap = STAGE_MIC_BYTES;
    s_f[STREAM_CONTACT].stage_cap = STAGE_CONTACT_BYTES;
    s_f[STREAM_VIDEO].stage_cap = STAGE_VIDEO_BYTES;
    s_time.stage_cap = STAGE_TIME_BYTES;

    for (int i = 0; i < STREAM_COUNT; i++) {
        s_f[i].stage = alloc_stage(s_f[i].stage_cap);
        if (s_f[i].stage == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    s_time.stage = alloc_stage(s_time.stage_cap);
    if (s_time.stage == NULL) {
        return ESP_ERR_NO_MEM;
    }

    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(writer_task, "writer", TASK_STACK, NULL, TASK_PRIO, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    static const session_stage_t stage = { "writer", stage_start, stage_stop };
    err = session_register_stage(&stage);
    if (err != ESP_OK) {
        return err;
    }
    logger_event("writer ready");
    return ESP_OK;
}

void writer_get_stats(writer_stats_t *out)
{
    *out = s_stats;
}

void writer_test_stall(uint32_t ms)
{
    atomic_store(&s_test_stall_ms, ms);
}