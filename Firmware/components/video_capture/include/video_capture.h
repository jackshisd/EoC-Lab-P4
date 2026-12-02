#pragma once

// Video capture: OV5647 camera -> ISP -> H.264 encoder -> media_buffer (STREAM_VIDEO).
//
// The camera and the encoder run continuously from video_init(), so exposure and white
// balance have settled and the encoder's reference chain is intact when a session starts.
// Frames are only pushed to the video buffer while a session is running (session stage
// "video", registered after the writer so it starts last and stops first).
//
// Pause: the gate flag is read once per frame, before the encoder. While paused, the live
// frame goes straight back to the camera and a pre-made black frame is encoded instead,
// so nothing past the encoder ever holds live content. If the black frame is missing,
// paused frames are dropped (fail closed, E406), never encoded live.

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t bitrate_bps;       // H.264 target bitrate
    uint8_t  gop;               // keyframe every N frames
    uint8_t  min_qp;
    uint8_t  max_qp;
    uint16_t warmup_frames;     // frames before video_ready() turns true (exposure settling)
    bool     require_video;     // REQUIRE_VIDEO: a session without a camera fails to start
    int      reset_gpio;        // camera reset pin, -1 if not wired
    int      pwdn_gpio;         // camera power-down pin, -1 if not wired
    uint32_t sccb_freq_hz;      // camera control bus speed, 0 = BOARD_I2C_FREQ_HZ (same as the OLED)
} video_config_t;

#define VIDEO_CONFIG_DEFAULT() {        \
    .bitrate_bps   = 8000000,           \
    .gop           = 30,                \
    .min_qp        = 20,                \
    .max_qp        = 40,                \
    .warmup_frames = 120,               \
    .require_video = false,             \
    .reset_gpio    = -1,                \
    .pwdn_gpio     = -1,                \
    .sccb_freq_hz  = 0,                 \
}

typedef struct {
    // Since boot
    uint32_t width;
    uint32_t height;
    uint32_t frames_captured;   // raw frames from the camera
    uint32_t frames_encoded;
    uint32_t encode_errors;
    uint32_t seq_gaps;          // raw frames the camera skipped (sequence number gaps)
    int32_t  max_encode_ms;
    bool     has_headers;       // SPS/PPS seen and cached
    bool     force_key_ok;      // the encoder accepts keyframe requests (false after the first refusal)

    // This session (cleared when a session starts)
    uint32_t pushed;            // frames the video buffer accepted
    uint32_t keyframes;
    uint32_t live_frames;
    uint64_t live_bytes;
    uint32_t blanked_frames;
    uint64_t blanked_bytes;
    uint32_t refused;           // frames the buffer refused (full, or larger than an item)
    uint32_t skipped_for_key;   // frames dropped while waiting for a keyframe
    uint32_t blank_dropped;     // paused frames dropped because no black frame was available
} video_stats_t;

// Starts the camera (SCCB on the shared I2C bus), the ISP and the H.264 encoder, and
// registers the "video" session stage. The stage is registered even if the camera fails,
// so a start can decide between audio-only and failing (require_video).
// Returns ESP_OK when frames are flowing; the error is in video_last_error().
esp_err_t video_init(i2c_master_bus_handle_t bus, const video_config_t *cfg);

// Waits until the camera has delivered warmup_frames frames. False on timeout or no camera.
bool video_wait_ready(uint32_t timeout_ms);

bool video_available(void);     // camera and encoder are running
bool video_ready(void);         // warm-up done
int  video_last_error(void);    // last E4xx code, 0 if none

// Asks the encoder for a keyframe on the next frame (if it supports it).
void video_request_keyframe(void);

void video_get_stats(video_stats_t *out);

// Test only: pretend the black frame is missing, to check that pausing fails closed.
void video_test_break_blank(bool broken);

#ifdef __cplusplus
}
#endif