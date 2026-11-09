#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "media_buffer.h"

// The single task that writes to the SD card during a recording.
//
// Capture tasks push chunks into media_buffer; the writer drains them, converts timestamps onto
// the session timeline, and writes raw streams plus a small timing file:
//
//   NNNNNN_MIC.WAV   microphones, WAV (the config below sets rate, channels and bits)
//   NNNNNN_CT.WAV    contact microphone, WAV
//   NNNNNN_VID.264   raw H.264 stream (created at the first keyframe, so a camera that never
//                    starts leaves no empty file)
//   NNNNNN_TIME.TXT  timestamps so the streams can be aligned afterwards (format below)
//
// Writes are gathered into 32 to 64 KB blocks (your SD benchmark showed these are fastest) and
// pushed to the card about once a second. Audio is drained before video, so under SD trouble the
// video buffer overflows before the audio buffers do.
//
// TIME.TXT is plain text. Lines starting with # are comments. Times are microseconds on the
// session timeline (0 = start of the recording). Byte offsets are positions in the file's data
// (after the 44 byte WAV header, or from the start of the .264 file).
//   V <frame> <time> <byte_offset> <keyframe 0|1>     one line per video frame
//   A <M|C> <byte_offset> <time>                      audio anchor, about once a second
//   G <M|C> <byte_offset> <lost_bytes>                data was lost here; this many bytes of
//                                                     silence were inserted to keep alignment
//   B <M|C|V> <byte_offset> <time> <1|0>              the pause gate closed (1) or opened (0)
//
// WAV files carry an "unknown length" size until the recording stops cleanly, when the real
// sizes are written. After a power loss they still play in ffmpeg and VLC, and
// "ffmpeg -i in.wav -c copy fixed.wav" repairs the header.
//
// The writer registers itself as a session stage. Register it after storage, before the capture
// stages, so files exist before capture starts and close after capture stops.

typedef struct {
    uint32_t sample_rate_hz;
    uint8_t  mic_channels;
    uint8_t  mic_bits;
    uint8_t  contact_channels;
    uint8_t  contact_bits;
} writer_config_t;

#define WRITER_CONFIG_DEFAULT() { \
    .sample_rate_hz = 48000, .mic_channels = 2, .mic_bits = 32, \
    .contact_channels = 1, .contact_bits = 16 }

typedef struct {
    uint64_t bytes[STREAM_COUNT];       // payload bytes written per stream
    uint32_t chunks[STREAM_COUNT];      // chunks written per stream
    uint32_t video_skipped;             // video frames discarded before the first keyframe
    uint32_t discarded[STREAM_COUNT];   // chunks thrown away because their file could not be used
    uint32_t write_failures;
    uint32_t slow_writes;               // single writes slower than 100 ms
    int32_t  max_write_ms;              // slowest single write
} writer_stats_t;

// Allocate staging memory, start the task and register the session stage. Also creates the media
// buffers with their default sizes if they do not exist yet. NULL cfg uses WRITER_CONFIG_DEFAULT.
esp_err_t writer_init(const writer_config_t *cfg);

// Statistics for the current or most recent session.
void writer_get_stats(writer_stats_t *out);

// Test only: make the writer pause for this long, to imitate a stalled SD card.
void writer_test_stall(uint32_t ms);