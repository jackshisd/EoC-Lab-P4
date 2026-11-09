#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

// One ring buffer per stream, in PSRAM. Capture tasks push timestamped chunks; the writer is the
// only consumer. Each stream has exactly one producer task and one consumer task.
//
// This is what decouples capture from the SD card: when the card stalls, the buffers fill up
// instead of the capture tasks blocking.
//
// What happens when a buffer is full (nothing here logs, because capture tasks must never wait on
// the console; the writer reports the drops):
//   Audio   the new chunk is dropped and counted. The next chunk that is accepted carries
//           MB_FLAG_DISCONTINUITY and lost_bytes, so the writer can fill the gap with silence and
//           keep the file aligned with the timeline.
//   Video   the frame is dropped, and every following frame is skipped until the next keyframe,
//           because a P-frame without its reference cannot be decoded. The skipped frames are
//           counted separately (resync_skipped).
// Audio buffers are sized for more seconds than video, so under SD trouble video is lost first.

typedef enum {
    STREAM_MIC,         // the two digital microphones (stereo)
    STREAM_CONTACT,     // contact microphone (mono)
    STREAM_VIDEO,       // encoded video
    STREAM_COUNT
} stream_id_t;

#define MB_FLAG_KEYFRAME       (1u << 0)   // video: a decodable keyframe
#define MB_FLAG_BLANKED        (1u << 1)   // the pause gate was closed: this data is silence or black
#define MB_FLAG_DISCONTINUITY  (1u << 2)   // data was lost just before this chunk (set by the buffer)

// Default sizes. At 48 kHz that is about 7.8 s of mic audio, 10 s of contact audio and 5 to 6 s of
// 8 Mbps video.
#define MEDIA_BUFFER_MIC_BYTES      (3 * 1024 * 1024)
#define MEDIA_BUFFER_CONTACT_BYTES  (1 * 1024 * 1024)
#define MEDIA_BUFFER_VIDEO_BYTES    (6 * 1024 * 1024)

typedef struct {
    size_t bytes[STREAM_COUNT];     // 0 leaves a stream unused
} media_buffer_config_t;

typedef struct {
    stream_id_t    stream;
    int64_t        t_us;            // capture stamp (timebase_now_us at capture)
    uint32_t       flags;
    uint32_t       lost_bytes;      // audio: bytes dropped just before this chunk
    size_t         len;
    const uint8_t *data;            // valid until media_buffer_release()
} media_chunk_t;

typedef struct {
    uint32_t pushed;
    uint32_t dropped_chunks;        // refused because the buffer was full
    uint32_t resync_skipped;        // video frames skipped while waiting for a keyframe
    uint64_t dropped_bytes;
    size_t   capacity;
    size_t   used_now;
    size_t   used_peak;             // fullest the buffer has been since the last reset
} media_buffer_stats_t;

// Allocate the buffers in PSRAM. NULL uses the default sizes. ESP_ERR_INVALID_STATE if already done.
esp_err_t media_buffer_init(const media_buffer_config_t *cfg);
void      media_buffer_deinit(void);

// ---- producer (one task per stream) ----
// ESP_OK: queued. ESP_ERR_NO_MEM: buffer full, chunk dropped. ESP_ERR_INVALID_STATE: video frame
// skipped while waiting for a keyframe. ESP_ERR_INVALID_SIZE: chunk larger than the buffer allows.
// Never blocks.
esp_err_t media_buffer_push(stream_id_t s, int64_t t_us, uint32_t flags, const void *data, size_t len);

// ---- consumer (the writer) ----
// Take the oldest chunk. Waits up to timeout_ms. Every successful pop must be followed by a release
// before the next pop on that stream.
bool media_buffer_pop(stream_id_t s, media_chunk_t *out, uint32_t timeout_ms);
void media_buffer_release(stream_id_t s, const media_chunk_t *chunk);

// Empty every buffer and clear its counters. Call only while no producer is running.
void media_buffer_reset(void);

void media_buffer_get_stats(stream_id_t s, media_buffer_stats_t *out);