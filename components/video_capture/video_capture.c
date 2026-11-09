#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdatomic.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_cache.h"
#include "linux/videodev2.h"
#include "esp_video_init.h"
#include "esp_video_device.h"
#include "video_capture.h"
#include "media_buffer.h"
#include "session.h"
#include "app_state.h"
#include "errors.h"
#include "logger.h"
#include "timebase.h"
#include "board.h"

#define CAP_BUFFER_COUNT      3                    // raw camera buffers (3 absorbs a slow encode)
#define TASK_STACK            6144
#define TASK_PRIO             5
#define FRAME_TIMEOUT_US      (1000 * 1000LL)      // no frame for this long: E403
#define HEALTH_PERIOD_US      (250 * 1000LL)
#define START_FRESH_US        (500 * 1000LL)       // a start wants a frame newer than this
#define START_WAIT_MS         2000
#define NAL_SCAN_BYTES        1024                 // SPS/PPS/IDR headers sit at the front of a frame
#define HDR_MAX               256
#define KEY_REQUEST_GAP_US    (500 * 1000LL)
#define ENC_FAIL_LIMIT        5                    // consecutive encoder failures before E404
#define BLANK_ALIGN           128                  // cache line, so the encoder's DMA sees our data
#define BLACK_Y               16
#define BLACK_C               128

// logger lines hold LOGGER_MSG_MAX (128) characters: keep every message below shorter than that.

// Layout of a V4L2_PIX_FMT_YUV420 frame on the P4. The ISP and the hardware H.264 encoder
// use O_UYY_E_VYY: every line is groups of three bytes, one chroma then two luma. Set this
// to 1 if your esp_video version hands out planar I420 instead. A wrong layout only makes
// the paused picture coloured stripes instead of black; it can never contain live content.
#ifndef VIDEO_BLACK_PLANAR
#define VIDEO_BLACK_PLANAR    0
#endif

static const char *TAG = "video";

typedef struct {
    int      cap_fd;
    int      m2m_fd;
    uint8_t *cap_buf[CAP_BUFFER_COUNT];
    uint8_t *enc_buf;               // encoder output (H.264), mmap'd
    size_t   enc_buf_len;
    uint8_t *black;                 // pre-made black frame, PSRAM, cache-line aligned
    size_t   frame_bytes;           // width * height * 3 / 2
    uint8_t *scratch;               // SPS/PPS + keyframe, when the encoder leaves the headers out
    size_t   scratch_len;
    uint32_t width;
    uint32_t height;
} cam_t;

// Capture task only
typedef struct {
    uint32_t warm;
    uint32_t last_seq;
    bool     have_seq;
    int      enc_fails;
    bool     blank_fault_sent;
    bool     can_force_key;
    int64_t  last_key_req_us;
    uint8_t  hdr[HDR_MAX];
    size_t   hdr_len;
} ctx_t;

static cam_t              s_cam = { .cap_fd = -1, .m2m_fd = -1 };
static ctx_t              s_ctx;
static video_config_t     s_cfg;
static bool               s_inited;
static atomic_bool        s_available;
static atomic_bool        s_ready;
static atomic_int         s_last_error;
static atomic_bool        s_recording;        // frames go to the video buffer
static atomic_bool        s_want_key;         // apply a keyframe request before the next encode
static atomic_bool        s_timeout_active;   // E403 raised, waiting for frames again
static atomic_bool        s_test_no_black;
static SemaphoreHandle_t  s_push_lock;        // stage start/stop vs. the capture task's push
static bool               s_need_key;         // under s_push_lock
static esp_timer_handle_t s_health_timer;
static int64_t            s_stream_on_us;

static portMUX_TYPE       s_stats_lock = portMUX_INITIALIZER_UNLOCKED;
static video_stats_t      s_stats;            // under s_stats_lock
static int64_t            s_last_frame_us;    // under s_stats_lock (64-bit is not atomic here)

#define STATS(...) do { portENTER_CRITICAL(&s_stats_lock); __VA_ARGS__; portEXIT_CRITICAL(&s_stats_lock); } while (0)

// ---------------------------------------------------------------------------
// Reporting
// ---------------------------------------------------------------------------
// While recording, faults go to the state machine (which logs them and shows "!").
// Otherwise they are only logged.
static void report(int code, const char *detail)
{
    if (atomic_load(&s_recording)) {
        if (detail) {
            logger_event("video: %s", detail);
        }
        app_post_event(EVT_FAULT, code);
    } else {
        logger_error(code, detail);
    }
}

static esp_err_t fail(int code, const char *what)
{
    atomic_store(&s_last_error, code);
    logger_error(code, what);
    return ESP_FAIL;
}

// ---------------------------------------------------------------------------
// V4L2 helpers
// ---------------------------------------------------------------------------
static esp_err_t set_ctrl(int fd, uint32_t id, int32_t value)
{
    struct v4l2_ext_controls controls;
    struct v4l2_ext_control control[1];

    memset(&controls, 0, sizeof(controls));
    memset(control, 0, sizeof(control));
    controls.ctrl_class = V4L2_CID_CODEC_CLASS;
    controls.count = 1;
    controls.controls = control;
    control[0].id = id;
    control[0].value = value;

    if (ioctl(fd, VIDIOC_S_EXT_CTRLS, &controls) != 0) {
        ESP_LOGW(TAG, "encoder control 0x%08" PRIx32 " = %" PRId32 " refused", id, value);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static bool cap_dequeue(struct v4l2_buffer *b)
{
    memset(b, 0, sizeof(*b));
    b->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b->memory = V4L2_MEMORY_MMAP;
    return ioctl(s_cam.cap_fd, VIDIOC_DQBUF, b) == 0;
}

static void cap_queue(struct v4l2_buffer *b)
{
    ioctl(s_cam.cap_fd, VIDIOC_QBUF, b);
}

// Encodes one raw frame. On success the H.264 data is in s_cam.enc_buf and enc_return()
// must be called once it has been used.
static bool encode(const uint8_t *src, size_t src_len, size_t *out_len)
{
    struct v4l2_buffer in, out;

    memset(&in, 0, sizeof(in));
    in.index = 0;
    in.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    in.memory = V4L2_MEMORY_USERPTR;
    in.m.userptr = (unsigned long)src;
    in.length = src_len;
    if (ioctl(s_cam.m2m_fd, VIDIOC_QBUF, &in) != 0) {
        return false;
    }

    memset(&out, 0, sizeof(out));
    out.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    out.memory = V4L2_MEMORY_MMAP;
    bool ok = ioctl(s_cam.m2m_fd, VIDIOC_DQBUF, &out) == 0;
    if (ok) {
        *out_len = out.bytesused;
    }
    ioctl(s_cam.m2m_fd, VIDIOC_DQBUF, &in);                // take the input buffer back
    return ok;
}

static void enc_return(void)
{
    struct v4l2_buffer b;
    memset(&b, 0, sizeof(b));
    b.index = 0;
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory = V4L2_MEMORY_MMAP;
    ioctl(s_cam.m2m_fd, VIDIOC_QBUF, &b);
}

// ---------------------------------------------------------------------------
// H.264 helpers
// ---------------------------------------------------------------------------
// Offset of the start code of the first NAL unit of the given type (5 = IDR, 7 = SPS), or -1.
static int find_nal(const uint8_t *d, size_t len, int type)
{
    for (size_t i = 0; i + 4 < len; i++) {
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
            if ((d[i + 3] & 0x1F) == type) {
                return (int)((i > 0 && d[i - 1] == 0) ? i - 1 : i);
            }
            i += 2;
        }
    }
    return -1;
}

// ---------------------------------------------------------------------------
// Black frame
// ---------------------------------------------------------------------------
static void fill_black(uint8_t *p, uint32_t w, uint32_t h)
{
#if VIDEO_BLACK_PLANAR
    size_t y = (size_t)w * h;
    memset(p, BLACK_Y, y);
    memset(p + y, BLACK_C, y / 2);
#else
    size_t line = (size_t)w * 3 / 2;
    for (size_t i = 0; i < line; i++) {
        p[i] = (i % 3 == 0) ? BLACK_C : BLACK_Y;
    }
    for (uint32_t r = 1; r < h; r++) {
        memcpy(p + r * line, p, line);
    }
#endif
}

static bool make_black(void)
{
    size_t n = (s_cam.frame_bytes + BLANK_ALIGN - 1) & ~(size_t)(BLANK_ALIGN - 1);
    uint8_t *p = heap_caps_aligned_calloc(BLANK_ALIGN, 1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    if (p == NULL) {
        p = heap_caps_aligned_calloc(BLANK_ALIGN, 1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (p == NULL) {
        return false;
    }
    fill_black(p, s_cam.width, s_cam.height);
    esp_cache_msync(p, n, ESP_CACHE_MSYNC_FLAG_DIR_C2M);  // the encoder reads it by DMA
    s_cam.black = p;
    return true;
}

// ---------------------------------------------------------------------------
// Opening the camera and the encoder
// ---------------------------------------------------------------------------
static void camera_close(void)
{
    if (s_cam.cap_fd >= 0) {
        close(s_cam.cap_fd);
        s_cam.cap_fd = -1;
    }
    if (s_cam.m2m_fd >= 0) {
        close(s_cam.m2m_fd);
        s_cam.m2m_fd = -1;
    }
    heap_caps_free(s_cam.black);
    heap_caps_free(s_cam.scratch);
    s_cam.black = NULL;
    s_cam.scratch = NULL;
}

static esp_err_t camera_open(i2c_master_bus_handle_t bus)
{
    struct v4l2_format fmt;
    struct v4l2_requestbuffers req;
    struct v4l2_buffer buf;

    // Sensor and CSI/ISP, with SCCB on the bus the board already owns
    esp_video_init_csi_config_t csi = {
        .sccb_config = {
            .init_sccb = false,
            .i2c_handle = bus,
            .freq = s_cfg.sccb_freq_hz ? s_cfg.sccb_freq_hz : BOARD_I2C_FREQ_HZ,
        },
        .reset_pin = s_cfg.reset_gpio,
        .pwdn_pin = s_cfg.pwdn_gpio,
    };
    esp_video_init_config_t vcfg = { .csi = &csi };

    // With no power-down or reset pin the sensor is already powered, so a missing camera
    // shows up here as a clean E401 instead of a driver error inside esp_video_init().
    if (s_cfg.pwdn_gpio < 0 && s_cfg.reset_gpio < 0 && !board_i2c_probe(BOARD_I2C_ADDR_CAMERA)) {
        char what[48];
        snprintf(what, sizeof(what), "no ACK from the camera at 0x%02X", BOARD_I2C_ADDR_CAMERA);
        return fail(ERR_CAMERA_NOT_FOUND, what);
    }
    esp_err_t err = esp_video_init(&vcfg);
    if (err != ESP_OK) {
        return fail(ERR_CAMERA_NOT_FOUND, "camera did not answer on the control bus");
    }

    s_cam.cap_fd = open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDONLY);
    if (s_cam.cap_fd < 0) {
        return fail(ERR_CAMERA_NOT_FOUND, "cannot open the camera device");
    }
    s_cam.m2m_fd = open(ESP_VIDEO_H264_DEVICE_NAME, O_RDONLY);
    if (s_cam.m2m_fd < 0) {
        return fail(ERR_CAMERA_START_FAILED, "cannot open the H.264 device (enabled in menuconfig?)");
    }

    set_ctrl(s_cam.m2m_fd, V4L2_CID_MPEG_VIDEO_H264_I_PERIOD, s_cfg.gop);
    set_ctrl(s_cam.m2m_fd, V4L2_CID_MPEG_VIDEO_BITRATE, (int32_t)s_cfg.bitrate_bps);
    set_ctrl(s_cam.m2m_fd, V4L2_CID_MPEG_VIDEO_H264_MIN_QP, s_cfg.min_qp);
    set_ctrl(s_cam.m2m_fd, V4L2_CID_MPEG_VIDEO_H264_MAX_QP, s_cfg.max_qp);

    // The sensor's default size (from menuconfig, 1920x1080 for the OV5647 setup)
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(s_cam.cap_fd, VIDIOC_G_FMT, &fmt) != 0) {
        return fail(ERR_CAMERA_START_FAILED, "cannot read the camera format");
    }
    s_cam.width = fmt.fmt.pix.width;
    s_cam.height = fmt.fmt.pix.height;
    s_cam.frame_bytes = (size_t)s_cam.width * s_cam.height * 3 / 2;

    // The encoder takes YUV420; the camera must offer it
    bool have_yuv = false;
    for (int i = 0; !have_yuv; i++) {
        struct v4l2_fmtdesc d = { .index = i, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
        if (ioctl(s_cam.cap_fd, VIDIOC_ENUM_FMT, &d) != 0) {
            break;
        }
        have_yuv = (d.pixelformat == V4L2_PIX_FMT_YUV420);
    }
    if (!have_yuv) {
        return fail(ERR_CAMERA_START_FAILED, "camera does not offer YUV420 for the encoder");
    }

    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = s_cam.width;
    fmt.fmt.pix.height = s_cam.height;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUV420;
    if (ioctl(s_cam.cap_fd, VIDIOC_S_FMT, &fmt) != 0) {
        return fail(ERR_CAMERA_START_FAILED, "camera refused YUV420");
    }

    memset(&req, 0, sizeof(req));
    req.count = CAP_BUFFER_COUNT;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (ioctl(s_cam.cap_fd, VIDIOC_REQBUFS, &req) != 0) {
        return fail(ERR_CAMERA_START_FAILED, "camera buffers");
    }
    for (int i = 0; i < CAP_BUFFER_COUNT; i++) {
        memset(&buf, 0, sizeof(buf));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (ioctl(s_cam.cap_fd, VIDIOC_QUERYBUF, &buf) != 0) {
            return fail(ERR_CAMERA_START_FAILED, "camera buffer query");
        }
        void *p = mmap(NULL, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, s_cam.cap_fd, buf.m.offset);
        if (p == NULL || p == MAP_FAILED) {
            return fail(ERR_CAMERA_START_FAILED, "camera buffer map");
        }
        s_cam.cap_buf[i] = p;
        if (ioctl(s_cam.cap_fd, VIDIOC_QBUF, &buf) != 0) {
            return fail(ERR_CAMERA_START_FAILED, "camera buffer queue");
        }
    }

    // Encoder input: raw frames, passed by pointer (camera buffers, or the black frame)
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    fmt.fmt.pix.width = s_cam.width;
    fmt.fmt.pix.height = s_cam.height;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUV420;
    if (ioctl(s_cam.m2m_fd, VIDIOC_S_FMT, &fmt) != 0) {
        return fail(ERR_CAMERA_START_FAILED, "encoder refused the input size");
    }
    memset(&req, 0, sizeof(req));
    req.count = 1;
    req.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    req.memory = V4L2_MEMORY_USERPTR;
    if (ioctl(s_cam.m2m_fd, VIDIOC_REQBUFS, &req) != 0) {
        return fail(ERR_CAMERA_START_FAILED, "encoder input buffer");
    }

    // Encoder output: H.264
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = s_cam.width;
    fmt.fmt.pix.height = s_cam.height;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_H264;
    if (ioctl(s_cam.m2m_fd, VIDIOC_S_FMT, &fmt) != 0) {
        return fail(ERR_CAMERA_START_FAILED, "encoder refused H.264 output");
    }
    memset(&req, 0, sizeof(req));
    req.count = 1;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (ioctl(s_cam.m2m_fd, VIDIOC_REQBUFS, &req) != 0) {
        return fail(ERR_CAMERA_START_FAILED, "encoder output buffer");
    }
    memset(&buf, 0, sizeof(buf));
    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buf.memory = V4L2_MEMORY_MMAP;
    buf.index = 0;
    if (ioctl(s_cam.m2m_fd, VIDIOC_QUERYBUF, &buf) != 0) {
        return fail(ERR_CAMERA_START_FAILED, "encoder output query");
    }
    void *ep = mmap(NULL, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, s_cam.m2m_fd, buf.m.offset);
    if (ep == NULL || ep == MAP_FAILED) {
        return fail(ERR_CAMERA_START_FAILED, "encoder output map");
    }
    s_cam.enc_buf = ep;
    s_cam.enc_buf_len = buf.length;
    if (ioctl(s_cam.m2m_fd, VIDIOC_QBUF, &buf) != 0) {
        return fail(ERR_CAMERA_START_FAILED, "encoder output queue");
    }

    // The black frame. Without it the camera still records live video, but paused
    // frames are dropped (fail closed), so it is reported, not fatal.
    if (!make_black()) {
        logger_error(ERR_BLANK_FRAME_FAULT, "no memory for the black frame");
    }
    s_cam.scratch_len = s_cam.enc_buf_len + HDR_MAX;
    s_cam.scratch = heap_caps_malloc(s_cam.scratch_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_cam.scratch == NULL) {
        s_cam.scratch_len = 0;                             // keyframes go out as the encoder made them
    }

    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(s_cam.m2m_fd, VIDIOC_STREAMON, &type) != 0) {
        return fail(ERR_CAMERA_START_FAILED, "encoder output stream");
    }
    type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    if (ioctl(s_cam.m2m_fd, VIDIOC_STREAMON, &type) != 0) {
        return fail(ERR_CAMERA_START_FAILED, "encoder input stream");
    }
    type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(s_cam.cap_fd, VIDIOC_STREAMON, &type) != 0) {
        return fail(ERR_CAMERA_START_FAILED, "camera stream");
    }
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// Keyframe requests
// ---------------------------------------------------------------------------
static void request_key(ctx_t *c)
{
    int64_t now = timebase_now_us();
    if (c->can_force_key && now - c->last_key_req_us >= KEY_REQUEST_GAP_US) {
        c->last_key_req_us = now;
        atomic_store(&s_want_key, true);
    }
}

static void apply_key_request(ctx_t *c)
{
    if (!atomic_exchange(&s_want_key, false) || !c->can_force_key) {
        return;
    }
#ifdef V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME
    if (set_ctrl(s_cam.m2m_fd, V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME, 1) == ESP_OK) {
        return;
    }
#endif
    c->can_force_key = false;
    STATS(s_stats.force_key_ok = false);
    logger_event("video: encoder cannot force keyframes; sessions start at the next one (<= %u frames)",
                 (unsigned)s_cfg.gop);
}

// ---------------------------------------------------------------------------
// One encoded frame into the video buffer (only while a session runs)
// ---------------------------------------------------------------------------
static void push_frame(ctx_t *c, const uint8_t *d, size_t len, bool key, bool has_sps,
                       bool blanked, int64_t t_us)
{
    xSemaphoreTake(s_push_lock, portMAX_DELAY);
    if (!atomic_load(&s_recording)) {
        xSemaphoreGive(s_push_lock);
        return;
    }
    if (s_need_key && !key) {
        STATS(s_stats.skipped_for_key++);
        request_key(c);
        xSemaphoreGive(s_push_lock);
        return;
    }

    // Every keyframe in the file carries its own SPS/PPS, so it can be decoded on its own
    const uint8_t *src = d;
    size_t n = len;
    if (key && !has_sps && c->hdr_len > 0 && c->hdr_len + len <= s_cam.scratch_len) {
        memcpy(s_cam.scratch, c->hdr, c->hdr_len);
        memcpy(s_cam.scratch + c->hdr_len, d, len);
        src = s_cam.scratch;
        n = c->hdr_len + len;
    }

    uint32_t flags = (key ? MB_FLAG_KEYFRAME : 0) | (blanked ? MB_FLAG_BLANKED : 0);
    esp_err_t err = media_buffer_push(STREAM_VIDEO, t_us, flags, src, n);
    bool too_big = false;
    if (err == ESP_OK) {
        s_need_key = false;
        STATS({
            s_stats.pushed++;
            if (key) s_stats.keyframes++;
            if (blanked) { s_stats.blanked_frames++; s_stats.blanked_bytes += n; }
            else         { s_stats.live_frames++;    s_stats.live_bytes += n; }
        });
    } else {
        // A frame is gone, so the P-frames after it would not decode. Restart at a keyframe.
        // (Overruns are counted and reported by the buffer and the writer.)
        s_need_key = true;
        too_big = (err == ESP_ERR_INVALID_SIZE);
        STATS(s_stats.refused++);
        request_key(c);
    }
    xSemaphoreGive(s_push_lock);

    if (too_big) {
        logger_error(ERR_VIDEO_BUFFER_OVERRUN, "frame too big for the video buffer");
    }
}

// ---------------------------------------------------------------------------
// The capture task: camera -> gate -> encoder -> buffer
// ---------------------------------------------------------------------------
static void note_frame(ctx_t *c, const struct v4l2_buffer *b, int64_t t_us)
{
    uint32_t gap = (c->have_seq && b->sequence > c->last_seq + 1) ? b->sequence - c->last_seq - 1 : 0;
    c->last_seq = b->sequence;
    c->have_seq = true;
    STATS({ s_stats.frames_captured++; s_stats.seq_gaps += gap; s_last_frame_us = t_us; });

    if (!atomic_load(&s_ready) && ++c->warm >= s_cfg.warmup_frames) {
        atomic_store(&s_ready, true);
        logger_event("video: camera warm after %u frames", (unsigned)c->warm);
    }
    if (atomic_exchange(&s_timeout_active, false)) {
        logger_event("video: frames are arriving again");
    }
}

static void encode_failed(ctx_t *c)
{
    STATS(s_stats.encode_errors++);
    if (++c->enc_fails == ENC_FAIL_LIMIT) {
        report(ERR_ENCODER_ERROR, "the encoder failed several frames in a row");
    }
    // The encoder may have lost a reference: restart the recorded stream at a keyframe
    xSemaphoreTake(s_push_lock, portMAX_DELAY);
    if (atomic_load(&s_recording)) {
        s_need_key = true;
    }
    xSemaphoreGive(s_push_lock);
    request_key(c);
}

static void capture_task(void *arg)
{
    (void)arg;
    ctx_t *c = &s_ctx;

    while (1) {
        struct v4l2_buffer cb;
        if (!cap_dequeue(&cb)) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        int64_t t_us = timebase_now_us();                  // stamped on arrival (design 3.5)
        bool paused = gate_is_paused();                    // one read decides content and flag

        note_frame(c, &cb, t_us);
        apply_key_request(c);

        size_t len = 0;
        bool ok;
        int64_t e0 = timebase_now_us();
        if (paused) {
            cap_queue(&cb);                                // the live frame never reaches the encoder
            const uint8_t *black = atomic_load(&s_test_no_black) ? NULL : s_cam.black;
            if (black == NULL) {
                if (atomic_load(&s_recording)) {
                    STATS(s_stats.blank_dropped++);
                }
                if (!c->blank_fault_sent) {
                    c->blank_fault_sent = true;
                    report(ERR_BLANK_FRAME_FAULT, "no black frame: video is dropped while paused");
                }
                continue;
            }
            ok = encode(black, s_cam.frame_bytes, &len);
        } else {
            ok = encode(s_cam.cap_buf[cb.index], cb.bytesused, &len);
            cap_queue(&cb);
        }
        int32_t ems = (int32_t)((timebase_now_us() - e0) / 1000);

        if (!ok) {
            encode_failed(c);                              // nothing is sent, live or otherwise
            continue;
        }
        c->enc_fails = 0;
        if (paused) {
            c->blank_fault_sent = false;
        }

        const uint8_t *d = s_cam.enc_buf;
        size_t scan = (len < NAL_SCAN_BYTES) ? len : NAL_SCAN_BYTES;
        int idr = find_nal(d, scan, 5);
        bool key = idr >= 0;
        int sps = key ? find_nal(d, scan, 7) : -1;
        bool has_sps = sps >= 0 && sps < idr;
        bool first_hdr = false;
        if (has_sps && (size_t)(idr - sps) <= HDR_MAX) {
            first_hdr = (c->hdr_len == 0);
            memcpy(c->hdr, d + sps, idr - sps);
            c->hdr_len = idr - sps;
        }
        STATS({
            s_stats.frames_encoded++;
            if (ems > s_stats.max_encode_ms) s_stats.max_encode_ms = ems;
            if (first_hdr) s_stats.has_headers = true;
        });
        if (first_hdr) {
            logger_event("video: SPS/PPS cached (%u bytes)", (unsigned)c->hdr_len);
        }

        push_frame(c, d, len, key, has_sps, paused, t_us);
        enc_return();
    }
}

// ---------------------------------------------------------------------------
// Frame timeout (E403)
// ---------------------------------------------------------------------------
static void health_cb(void *arg)
{
    (void)arg;
    int64_t last;
    portENTER_CRITICAL(&s_stats_lock);
    last = s_last_frame_us;
    portEXIT_CRITICAL(&s_stats_lock);

    int64_t ref = (last != 0) ? last : s_stream_on_us;
    if (timebase_now_us() - ref > FRAME_TIMEOUT_US && !atomic_load(&s_timeout_active)) {
        atomic_store(&s_timeout_active, true);
        atomic_store(&s_last_error, ERR_FRAME_TIMEOUT);
        report(ERR_FRAME_TIMEOUT, "no frames from the camera for over 1 s");
    }
}

static bool frame_fresh(void)
{
    int64_t last;
    portENTER_CRITICAL(&s_stats_lock);
    last = s_last_frame_us;
    portEXIT_CRITICAL(&s_stats_lock);
    return last != 0 && timebase_now_us() - last < START_FRESH_US;
}

// ---------------------------------------------------------------------------
// Session stage
// ---------------------------------------------------------------------------
static int no_video(const char *why)
{
    if (s_cfg.require_video) {
        logger_error(ERR_CAMERA_START_FAILED, why);
        return ERR_CAMERA_START_FAILED;
    }
    char msg[96];
    snprintf(msg, sizeof(msg), "%s; recording audio only", why);
    logger_error(ERR_CAMERA_START_FAILED, msg);
    return 0;
}

static int stage_start(void)
{
    if (!atomic_load(&s_available)) {
        return no_video("no camera");
    }

    int64_t deadline = timebase_now_us() + (int64_t)START_WAIT_MS * 1000;
    while (!frame_fresh() && timebase_now_us() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    bool fresh = frame_fresh();
    if (!fresh) {
        int code = no_video("no frames from the camera");
        if (code != 0) {
            return code;
        }
        // Not required: arm the stage anyway, so frames are recorded if the camera comes back
    }

    xSemaphoreTake(s_push_lock, portMAX_DELAY);
    STATS({
        s_stats.pushed = 0;
        s_stats.keyframes = 0;
        s_stats.live_frames = 0;
        s_stats.live_bytes = 0;
        s_stats.blanked_frames = 0;
        s_stats.blanked_bytes = 0;
        s_stats.refused = 0;
        s_stats.skipped_for_key = 0;
        s_stats.blank_dropped = 0;
    });
    s_need_key = true;                                     // the file starts at a keyframe
    atomic_store(&s_recording, true);
    xSemaphoreGive(s_push_lock);
    atomic_store(&s_want_key, true);                       // ...which should come right away

    if (fresh) {
        logger_event("video: recording %ux%u H.264%s", (unsigned)s_cam.width, (unsigned)s_cam.height,
                     atomic_load(&s_ready) ? "" : " (camera still warming up)");
    }
    return 0;
}

static int stage_stop(void)
{
    xSemaphoreTake(s_push_lock, portMAX_DELAY);           // waits for a push in progress
    bool was = atomic_exchange(&s_recording, false);
    xSemaphoreGive(s_push_lock);

    if (was) {
        video_stats_t st;
        video_get_stats(&st);
        logger_event("video: stopped, %u frames (%u live, %u blanked, %u key)",
                     (unsigned)st.pushed, (unsigned)st.live_frames, (unsigned)st.blanked_frames,
                     (unsigned)st.keyframes);
        logger_event("video: %u refused, %u skipped for a keyframe, %u dropped while paused",
                     (unsigned)st.refused, (unsigned)st.skipped_for_key, (unsigned)st.blank_dropped);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
esp_err_t video_init(i2c_master_bus_handle_t bus, const video_config_t *cfg)
{
    if (s_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    video_config_t def = VIDEO_CONFIG_DEFAULT();
    s_cfg = cfg ? *cfg : def;

    s_push_lock = xSemaphoreCreateMutex();
    if (s_push_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s_inited = true;

    // Registered before the camera is touched: the stage decides at every start whether a
    // session can go on without video (require_video).
    static const session_stage_t stage = { "video", stage_start, stage_stop };
    esp_err_t err = session_register_stage(&stage);
    if (err != ESP_OK) {
        return err;
    }

    if (bus == NULL) {
        fail(ERR_CAMERA_NOT_FOUND, "no I2C bus for the camera");
        return ESP_ERR_INVALID_ARG;
    }
    if (camera_open(bus) != ESP_OK) {
        camera_close();
        return ESP_FAIL;
    }

    memset(&s_ctx, 0, sizeof(s_ctx));
    s_ctx.can_force_key = true;
    STATS({
        memset(&s_stats, 0, sizeof(s_stats));
        s_stats.width = s_cam.width;
        s_stats.height = s_cam.height;
        s_stats.force_key_ok = true;
        s_last_frame_us = 0;
    });
    s_stream_on_us = timebase_now_us();

    if (xTaskCreate(capture_task, "video", TASK_STACK, NULL, TASK_PRIO, NULL) != pdPASS) {
        camera_close();
        fail(ERR_TASK_CREATE_FAILED, "video capture task");
        return ESP_ERR_NO_MEM;
    }
    atomic_store(&s_available, true);

    const esp_timer_create_args_t targs = { .callback = health_cb, .name = "video_health" };
    if (esp_timer_create(&targs, &s_health_timer) == ESP_OK) {
        esp_timer_start_periodic(s_health_timer, HEALTH_PERIOD_US);
    }

    logger_event("video: %ux%u H.264 %u kbps, GOP %u, QP %u-%u, warm-up %u frames",
                 (unsigned)s_cam.width, (unsigned)s_cam.height, (unsigned)(s_cfg.bitrate_bps / 1000),
                 (unsigned)s_cfg.gop, (unsigned)s_cfg.min_qp, (unsigned)s_cfg.max_qp,
                 (unsigned)s_cfg.warmup_frames);
    return ESP_OK;
}

bool video_wait_ready(uint32_t timeout_ms)
{
    int64_t deadline = timebase_now_us() + (int64_t)timeout_ms * 1000;
    while (atomic_load(&s_available) && !atomic_load(&s_ready)) {
        if (timebase_now_us() >= deadline) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return atomic_load(&s_ready);
}

bool video_available(void)
{
    return atomic_load(&s_available);
}

bool video_ready(void)
{
    return atomic_load(&s_ready);
}

int video_last_error(void)
{
    return atomic_load(&s_last_error);
}

void video_request_keyframe(void)
{
    atomic_store(&s_want_key, true);
}

void video_get_stats(video_stats_t *out)
{
    portENTER_CRITICAL(&s_stats_lock);
    *out = s_stats;
    portEXIT_CRITICAL(&s_stats_lock);
}

void video_test_break_blank(bool broken)
{
    atomic_store(&s_test_no_black, broken);
}