#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "esp_heap_caps.h"
#include "media_buffer.h"

// Stored in front of every chunk's data inside the ring buffer.
typedef struct {
    int64_t  t_us;
    uint32_t flags;
    uint32_t lost_bytes;
} chunk_hdr_t;

typedef struct {
    RingbufHandle_t    rb;
    StaticRingbuffer_t rb_struct;        // control structure, in internal RAM
    uint8_t           *storage;          // the data, in PSRAM
    size_t             capacity;

    // Producer side
    uint32_t lost_bytes;                 // audio bytes dropped since the last accepted chunk
    bool     need_key;                   // video: skip frames until a keyframe

    // Statistics (written by the producer, read by anyone)
    uint32_t pushed;
    uint32_t dropped_chunks;
    uint32_t resync_skipped;
    uint64_t dropped_bytes;
    size_t   used_peak;

    // Consumer side
    void *held_item;

    volatile size_t used;      // bytes currently queued, including ring buffer item headers
    size_t held_cost;
    
} stream_t;

static stream_t s_streams[STREAM_COUNT];
static bool     s_ready;

static void reset_counters(stream_t *s)
{
    s->lost_bytes = 0;
    s->need_key = false;
    s->pushed = 0;
    s->dropped_chunks = 0;
    s->resync_skipped = 0;
    s->dropped_bytes = 0;
    s->used_peak = 0;
    s->used = 0;
    s->held_cost = 0;
}

#define RB_HDR 8
static size_t item_cost(size_t total) { return RB_HDR + ((total + 3) & ~(size_t)3); }

void media_buffer_deinit(void)
{
    for (int i = 0; i < STREAM_COUNT; i++) {
        stream_t *s = &s_streams[i];
        if (s->rb) {
            vRingbufferDelete(s->rb);
        }
        if (s->storage) {
            heap_caps_free(s->storage);
        }
        memset(s, 0, sizeof(*s));
    }
    s_ready = false;
}

esp_err_t media_buffer_init(const media_buffer_config_t *cfg)
{
    if (s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    media_buffer_config_t defaults = {
        .bytes = {
            [STREAM_MIC]     = MEDIA_BUFFER_MIC_BYTES,
            [STREAM_CONTACT] = MEDIA_BUFFER_CONTACT_BYTES,
            [STREAM_VIDEO]   = MEDIA_BUFFER_VIDEO_BYTES,
        },
    };
    if (cfg == NULL) {
        cfg = &defaults;
    }

    for (int i = 0; i < STREAM_COUNT; i++) {
        stream_t *s = &s_streams[i];
        memset(s, 0, sizeof(*s));

        size_t size = cfg->bytes[i] & ~(size_t)3;          // no-split buffers need a multiple of 4
        if (size == 0) {
            continue;
        }

        s->storage = heap_caps_aligned_alloc(4, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s->storage == NULL) {
            media_buffer_deinit();
            return ESP_ERR_NO_MEM;
        }
        s->rb = xRingbufferCreateStatic(size, RINGBUF_TYPE_NOSPLIT, s->storage, &s->rb_struct);
        if (s->rb == NULL) {
            media_buffer_deinit();
            return ESP_ERR_NO_MEM;
        }
        s->capacity = size;
    }

    s_ready = true;
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// Producer
// ---------------------------------------------------------------------------
static void note_drop(stream_t *s, stream_id_t id, size_t len)
{
    s->dropped_chunks++;
    s->dropped_bytes += len;
    if (id == STREAM_VIDEO) {
        s->need_key = true;                  // everything until the next keyframe is useless
    } else {
        s->lost_bytes += (uint32_t)len;      // the writer fills this much silence
    }
}

esp_err_t media_buffer_push(stream_id_t id, int64_t t_us, uint32_t flags, const void *data, size_t len)
{
    if ((int)id < 0 || id >= STREAM_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    stream_t *s = &s_streams[id];
    if (s->rb == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    size_t total = sizeof(chunk_hdr_t) + len;
    if (total > xRingbufferGetMaxItemSize(s->rb)) {
        return ESP_ERR_INVALID_SIZE;
    }

    // After a video loss, only a keyframe can restart the stream
    if (id == STREAM_VIDEO && s->need_key && !(flags & MB_FLAG_KEYFRAME)) {
        s->resync_skipped++;
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t *item = NULL;
    if (xRingbufferSendAcquire(s->rb, (void **)&item, total, 0) != pdTRUE) {
        note_drop(s, id, len);
        return ESP_ERR_NO_MEM;
    }

    chunk_hdr_t hdr = {
        .t_us = t_us,
        .flags = flags | (s->lost_bytes ? MB_FLAG_DISCONTINUITY : 0),
        .lost_bytes = s->lost_bytes,
    };
    memcpy(item, &hdr, sizeof(hdr));
    memcpy(item + sizeof(hdr), data, len);

    // Count the bytes before the consumer can see the item, so the counter never dips below zero
    size_t used = __atomic_add_fetch(&s->used, item_cost(total), __ATOMIC_RELAXED);
    if (used > s->used_peak) {
        s->used_peak = used;
    }
    xRingbufferSendComplete(s->rb, item);

    s->lost_bytes = 0;
    if (id == STREAM_VIDEO && (flags & MB_FLAG_KEYFRAME)) {
        s->need_key = false;
    }
    s->pushed++;
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// Consumer
// ---------------------------------------------------------------------------
bool media_buffer_pop(stream_id_t id, media_chunk_t *out, uint32_t timeout_ms)
{
    if ((int)id < 0 || id >= STREAM_COUNT || out == NULL) {
        return false;
    }
    stream_t *s = &s_streams[id];
    if (s->rb == NULL || s->held_item != NULL) {
        return false;                        // not set up, or the last chunk was not released
    }

    size_t size = 0;
    void *item = xRingbufferReceive(s->rb, &size, pdMS_TO_TICKS(timeout_ms));
    if (item == NULL) {
        return false;
    }
    

    chunk_hdr_t hdr;
    memcpy(&hdr, item, sizeof(hdr));

    out->stream = id;
    out->t_us = hdr.t_us;
    out->flags = hdr.flags;
    out->lost_bytes = hdr.lost_bytes;
    out->len = size - sizeof(hdr);
    out->data = (const uint8_t *)item + sizeof(hdr);
    s->held_item = item;
    s->held_cost = item_cost(size);
    return true;
}

void media_buffer_release(stream_id_t id, const media_chunk_t *chunk)
{
    (void)chunk;
    if ((int)id < 0 || id >= STREAM_COUNT) {
        return;
    }
    stream_t *s = &s_streams[id];
    if (s->rb != NULL && s->held_item != NULL) {
        
        __atomic_sub_fetch(&s->used, s->held_cost, __ATOMIC_RELAXED);
        vRingbufferReturnItem(s->rb, s->held_item);
        s->held_item = NULL;
    }
}

void media_buffer_reset(void)
{
    for (int i = 0; i < STREAM_COUNT; i++) {
        stream_t *s = &s_streams[i];
        if (s->rb == NULL) {
            continue;
        }
        if (s->held_item != NULL) {
            vRingbufferReturnItem(s->rb, s->held_item);
            s->held_item = NULL;
        }
        size_t size;
        void *item;
        while ((item = xRingbufferReceive(s->rb, &size, 0)) != NULL) {
            vRingbufferReturnItem(s->rb, item);
        }
        reset_counters(s);
    }
}

void media_buffer_get_stats(stream_id_t id, media_buffer_stats_t *out)
{
    memset(out, 0, sizeof(*out));
    if ((int)id < 0 || id >= STREAM_COUNT || s_streams[id].rb == NULL) {
        return;
    }
    stream_t *s = &s_streams[id];

    out->pushed = s->pushed;
    out->dropped_chunks = s->dropped_chunks;
    out->resync_skipped = s->resync_skipped;
    out->dropped_bytes = s->dropped_bytes;
    out->capacity = s->capacity;
    out->used_now = s->used;            // new
    out->used_peak = s->used_peak;
}