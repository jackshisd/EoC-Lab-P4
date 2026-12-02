/*
 * Button-controlled MJPEG recorder test.
 * ESP32-P4 + OV5647 camera + SD card + OLED + button.
 *
 * Adapted from Espressif's esp_video "image_storage/sd_card" example.
 *
 * Behaviour:
 *   - The camera starts streaming at boot and keeps running, so auto-exposure
 *     and white balance have settled by the time you record. Recording is
 *     blocked until WARMUP_FRAMES frames have gone by ("WARMING UP").
 *   - LONG press (held 500 ms) starts recording to /sdmmc/RECnnnn.MJP
 *   - LONG press again stops and saves.
 *   - Short presses are ignored in this test.
 *   - The OLED shows WARMING UP / READY / timer + RECORDING / SAVING / SAVED / ERROR.
 *
 * Output file: a plain stream of JPEG frames (open in VLC, or convert with ffmpeg).
 * New files never overwrite old ones: the next free RECnnnn number is used.
 *
 * Requires menuconfig: Example Configuration -> Example Video Configuration ->
 * Image Encoding Format = MJPEG.
 */

#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <inttypes.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/errno.h>
#include <sys/stat.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_timer.h"
#include "esp_err.h"
#include "esp_log.h"
#include "example_video_common.h"
#include "oled.h"

#if !CONFIG_EXAMPLE_FORMAT_MJPEG
#error "Set Example Configuration -> Example Video Configuration -> Image Encoding Format to MJPEG"
#endif

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------
#define BUTTON_GPIO               33
#define POLL_MS                   10
#define DEBOUNCE_SAMPLES          3          // 3 x 10 ms = 30 ms
#define LONG_PRESS_MS             500

#define RECORD_FPS                10         // frames written per second (old unit was capped at 10)
#define WARMUP_FRAMES             120        // frames to let exposure/white balance settle
#define VIDEO_BUFFER_COUNT        2
#define VIDEO_ENCODER_BUFFER_COUNT 1
#define MOUNT_POINT               CONFIG_EXAMPLE_SDMMC_MOUNT_POINT
#define MAX_FILE_INDEX            9999
#define SAVED_SHOW_US             (3 * 1000000LL)
#define ERROR_SHOW_US             (3 * 1000000LL)

// Error codes (from the design doc)
#define ERR_WRITE_FAILED          207        // E207 SD write error
#define ERR_FILE_OPEN_FAILED      208        // E208 file open/create failed
#define ERR_NO_FREE_FILENAME      211        // E211 no free filename
#define ERR_ENCODER               404        // E404 encoder error

static const char *TAG = "recorder";

// ---------------------------------------------------------------------------
// Shared state (written by the camera task, read by the OLED task)
// ---------------------------------------------------------------------------
typedef enum {
    ST_WARMUP,
    ST_IDLE,
    ST_RECORDING,
    ST_SAVING,
    ST_SAVED,
    ST_ERROR,
} state_t;

typedef struct {
    volatile state_t  state;
    volatile uint32_t frames;
    volatile int64_t  rec_start_us;
    volatile int      file_idx;
    volatile int      err_code;
    volatile int64_t  until_us;     // when SAVED / ERROR screens end
} shared_t;

static shared_t s_g = { .state = ST_WARMUP };

typedef enum { EVT_TOGGLE = 1 } evt_t;
static QueueHandle_t s_evt_q;

// ---------------------------------------------------------------------------
// Camera + encoder (V4L2), adapted from the example
// ---------------------------------------------------------------------------
typedef struct {
    int      cap_fd;
    int      m2m_fd;
    uint8_t *cap_buffer[VIDEO_BUFFER_COUNT];
    uint8_t *m2m_cap_buffer;
    example_storage_handle_t fatfs;
} cam_t;

static cam_t s_cam;

static esp_err_t set_codec_control(int fd, uint32_t ctrl_class, uint32_t id, int32_t value)
{
    struct v4l2_ext_controls controls;
    struct v4l2_ext_control control[1];

    memset(&controls, 0, sizeof(controls));
    memset(control, 0, sizeof(control));
    controls.ctrl_class = ctrl_class;
    controls.count = 1;
    controls.controls = control;
    control[0].id = id;
    control[0].value = value;

    if (ioctl(fd, VIDIOC_S_EXT_CTRLS, &controls) != 0) {
        ESP_LOGW(TAG, "failed to set control: %" PRIu32, id);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t cam_init(cam_t *c)
{
    struct v4l2_capability capability;
    struct v4l2_format format;
    struct v4l2_format init_format;
    struct v4l2_requestbuffers req;
    struct v4l2_buffer buf;
    uint32_t capture_fmt = 0;

    // Camera device
    c->cap_fd = open(EXAMPLE_CAM_DEV_PATH, O_RDONLY);
    if (c->cap_fd < 0) {
        ESP_LOGE(TAG, "cannot open camera device");
        return ESP_FAIL;
    }
    ESP_ERROR_CHECK(ioctl(c->cap_fd, VIDIOC_QUERYCAP, &capability));

    // JPEG encoder device
    c->m2m_fd = open(ESP_VIDEO_JPEG_DEVICE_NAME, O_RDONLY);
    if (c->m2m_fd < 0) {
        ESP_LOGE(TAG, "cannot open JPEG device");
        return ESP_FAIL;
    }
    ESP_ERROR_CHECK(ioctl(c->m2m_fd, VIDIOC_QUERYCAP, &capability));
    set_codec_control(c->m2m_fd, V4L2_CID_JPEG_CLASS, V4L2_CID_JPEG_COMPRESSION_QUALITY,
                      CONFIG_EXAMPLE_JPEG_COMPRESSION_QUALITY);

    // Use the sensor's default frame size
    memset(&init_format, 0, sizeof(init_format));
    init_format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(c->cap_fd, VIDIOC_G_FMT, &init_format) != 0) {
        ESP_LOGE(TAG, "failed to get format");
        return ESP_FAIL;
    }
    uint32_t width = init_format.fmt.pix.width;
    uint32_t height = init_format.fmt.pix.height;

    // Pick a camera output format that the JPEG encoder accepts
    const uint32_t jpeg_input_formats[] = {
        V4L2_PIX_FMT_RGB565,
        V4L2_PIX_FMT_UYVY,
        V4L2_PIX_FMT_RGB24,
        V4L2_PIX_FMT_GREY,
    };
    int num_fmts = sizeof(jpeg_input_formats) / sizeof(jpeg_input_formats[0]);
    int fmt_index = 0;
    while (!capture_fmt) {
        struct v4l2_fmtdesc fmtdesc = {
            .index = fmt_index++,
            .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        };
        if (ioctl(c->cap_fd, VIDIOC_ENUM_FMT, &fmtdesc) != 0) {
            break;
        }
        for (int i = 0; i < num_fmts; i++) {
            if (jpeg_input_formats[i] == fmtdesc.pixelformat) {
                capture_fmt = jpeg_input_formats[i];
                break;
            }
        }
    }
    if (!capture_fmt) {
        ESP_LOGE(TAG, "camera output format not supported by the JPEG encoder");
        return ESP_ERR_NOT_SUPPORTED;
    }
    ESP_LOGI(TAG, "camera %" PRIu32 "x%" PRIu32 ", capture format fourcc 0x%08" PRIx32,
             width, height, capture_fmt);

    // Camera capture stream
    memset(&format, 0, sizeof(format));
    format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    format.fmt.pix.width = width;
    format.fmt.pix.height = height;
    format.fmt.pix.pixelformat = capture_fmt;
    ESP_ERROR_CHECK(ioctl(c->cap_fd, VIDIOC_S_FMT, &format));

    memset(&req, 0, sizeof(req));
    req.count = VIDEO_BUFFER_COUNT;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    ESP_ERROR_CHECK(ioctl(c->cap_fd, VIDIOC_REQBUFS, &req));

    for (int i = 0; i < VIDEO_BUFFER_COUNT; i++) {
        memset(&buf, 0, sizeof(buf));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        ESP_ERROR_CHECK(ioctl(c->cap_fd, VIDIOC_QUERYBUF, &buf));
        c->cap_buffer[i] = (uint8_t *)mmap(NULL, buf.length, PROT_READ | PROT_WRITE,
                                           MAP_SHARED, c->cap_fd, buf.m.offset);
        assert(c->cap_buffer[i]);
        ESP_ERROR_CHECK(ioctl(c->cap_fd, VIDIOC_QBUF, &buf));
    }

    // Encoder input (raw frames from the camera, passed by pointer)
    memset(&format, 0, sizeof(format));
    format.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    format.fmt.pix.width = width;
    format.fmt.pix.height = height;
    format.fmt.pix.pixelformat = capture_fmt;
    ESP_ERROR_CHECK(ioctl(c->m2m_fd, VIDIOC_S_FMT, &format));

    memset(&req, 0, sizeof(req));
    req.count = VIDEO_ENCODER_BUFFER_COUNT;
    req.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    req.memory = V4L2_MEMORY_USERPTR;
    ESP_ERROR_CHECK(ioctl(c->m2m_fd, VIDIOC_REQBUFS, &req));

    // Encoder output (JPEG data)
    memset(&format, 0, sizeof(format));
    format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    format.fmt.pix.width = width;
    format.fmt.pix.height = height;
    format.fmt.pix.pixelformat = V4L2_PIX_FMT_JPEG;
    ESP_ERROR_CHECK(ioctl(c->m2m_fd, VIDIOC_S_FMT, &format));

    memset(&req, 0, sizeof(req));
    req.count = 1;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    ESP_ERROR_CHECK(ioctl(c->m2m_fd, VIDIOC_REQBUFS, &req));

    memset(&buf, 0, sizeof(buf));
    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buf.memory = V4L2_MEMORY_MMAP;
    buf.index = 0;
    ESP_ERROR_CHECK(ioctl(c->m2m_fd, VIDIOC_QUERYBUF, &buf));
    c->m2m_cap_buffer = (uint8_t *)mmap(NULL, buf.length, PROT_READ | PROT_WRITE,
                                        MAP_SHARED, c->m2m_fd, buf.m.offset);
    assert(c->m2m_cap_buffer);
    ESP_ERROR_CHECK(ioctl(c->m2m_fd, VIDIOC_QBUF, &buf));

    return ESP_OK;
}

static void cam_stream_on(cam_t *c)
{
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    ESP_ERROR_CHECK(ioctl(c->m2m_fd, VIDIOC_STREAMON, &type));
    type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    ESP_ERROR_CHECK(ioctl(c->m2m_fd, VIDIOC_STREAMON, &type));
    type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    ESP_ERROR_CHECK(ioctl(c->cap_fd, VIDIOC_STREAMON, &type));
}

// Wait for the next raw frame from the camera.
static esp_err_t cap_dequeue(cam_t *c, struct v4l2_buffer *cap_buf)
{
    memset(cap_buf, 0, sizeof(*cap_buf));
    cap_buf->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    cap_buf->memory = V4L2_MEMORY_MMAP;
    return (ioctl(c->cap_fd, VIDIOC_DQBUF, cap_buf) == 0) ? ESP_OK : ESP_FAIL;
}

// Give a raw frame buffer back to the camera.
static void cap_queue(cam_t *c, struct v4l2_buffer *cap_buf)
{
    ioctl(c->cap_fd, VIDIOC_QBUF, cap_buf);
}

// Encode one raw frame to JPEG. The raw buffer is always handed back to the
// camera. On success the JPEG is in c->m2m_cap_buffer (length in *len), and
// jpeg_return() must be called after the data has been written.
static esp_err_t encode_frame(cam_t *c, struct v4l2_buffer *cap_buf, size_t *len)
{
    struct v4l2_buffer out_buf, jpg_buf;
    esp_err_t ret = ESP_FAIL;

    memset(&out_buf, 0, sizeof(out_buf));
    out_buf.index = 0;
    out_buf.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    out_buf.memory = V4L2_MEMORY_USERPTR;
    out_buf.m.userptr = (unsigned long)c->cap_buffer[cap_buf->index];
    out_buf.length = cap_buf->bytesused;
    if (ioctl(c->m2m_fd, VIDIOC_QBUF, &out_buf) != 0) {
        cap_queue(c, cap_buf);
        return ESP_FAIL;
    }

    memset(&jpg_buf, 0, sizeof(jpg_buf));
    jpg_buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    jpg_buf.memory = V4L2_MEMORY_MMAP;
    if (ioctl(c->m2m_fd, VIDIOC_DQBUF, &jpg_buf) == 0) {
        *len = jpg_buf.bytesused;
        ret = ESP_OK;
    }

    cap_queue(c, cap_buf);
    ioctl(c->m2m_fd, VIDIOC_DQBUF, &out_buf);
    return ret;
}

static void jpeg_return(cam_t *c)
{
    struct v4l2_buffer b;
    memset(&b, 0, sizeof(b));
    b.index = 0;
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory = V4L2_MEMORY_MMAP;
    ioctl(c->m2m_fd, VIDIOC_QBUF, &b);
}

// ---------------------------------------------------------------------------
// Recording session
// ---------------------------------------------------------------------------
typedef struct {
    FILE    *f;
    int      idx;
    int64_t  start_us;
    int64_t  next_due_us;
    uint32_t frames;
    uint64_t bytes;
    int64_t  max_write_us;
    int64_t  max_sync_us;
    uint32_t slow_writes;      // writes slower than 100 ms
    uint32_t late_resets;      // times the 10 fps schedule fell behind
} rec_t;

static int s_next_index = 1;

// Find the next RECnnnn.MJP that does not exist yet (never overwrite).
static int next_free_index(void)
{
    char path[64];
    struct stat st;
    while (s_next_index <= MAX_FILE_INDEX) {
        snprintf(path, sizeof(path), "%s/REC%04d.MJP", MOUNT_POINT, s_next_index);
        if (stat(path, &st) != 0) {
            return s_next_index;
        }
        s_next_index++;
    }
    return -1;
}

static void enter_error(int code)
{
    s_g.err_code = code;
    s_g.until_us = esp_timer_get_time() + ERROR_SHOW_US;
    s_g.state = ST_ERROR;
    ESP_LOGE(TAG, "ERROR E%d", code);
}

static void rec_start(rec_t *r)
{
    int idx = next_free_index();
    if (idx < 0) {
        enter_error(ERR_NO_FREE_FILENAME);
        return;
    }

    char path[64];
    snprintf(path, sizeof(path), "%s/REC%04d.MJP", MOUNT_POINT, idx);
    FILE *f = fopen(path, "wb");
    if (!f) {
        enter_error(ERR_FILE_OPEN_FAILED);
        return;
    }

    memset(r, 0, sizeof(*r));
    r->f = f;
    r->idx = idx;
    r->start_us = esp_timer_get_time();
    r->next_due_us = r->start_us;
    s_next_index = idx + 1;

    s_g.file_idx = idx;
    s_g.frames = 0;
    s_g.rec_start_us = r->start_us;
    s_g.state = ST_RECORDING;
    ESP_LOGI(TAG, "recording started: %s", path);
}

static void rec_stop(rec_t *r)
{
    s_g.state = ST_SAVING;
    int64_t t0 = esp_timer_get_time();
    fflush(r->f);
    fsync(fileno(r->f));
    fclose(r->f);
    r->f = NULL;
    int64_t t1 = esp_timer_get_time();

    double secs = (double)(t1 - r->start_us) / 1e6;
    ESP_LOGI(TAG, "saved REC%04d.MJP: %u frames, %.1f MB, %.1f s, %.1f fps",
             r->idx, (unsigned)r->frames, (double)r->bytes / (1024.0 * 1024.0),
             secs, secs > 0 ? r->frames / secs : 0.0);
    ESP_LOGI(TAG, "write stats: max write %lld ms, max sync %lld ms, writes >100ms: %u, schedule resets: %u, close took %lld ms",
             (long long)(r->max_write_us / 1000), (long long)(r->max_sync_us / 1000),
             (unsigned)r->slow_writes, (unsigned)r->late_resets,
             (long long)((t1 - t0) / 1000));

    s_g.until_us = t1 + SAVED_SHOW_US;
    s_g.state = ST_SAVED;
}

static void rec_abort(rec_t *r, int code)
{
    if (r->f) {
        fclose(r->f);
        r->f = NULL;
    }
    enter_error(code);
}

static void rec_write(rec_t *r, const uint8_t *data, size_t len)
{
    int64_t t0 = esp_timer_get_time();
    size_t n = fwrite(data, 1, len, r->f);
    int64_t dt = esp_timer_get_time() - t0;

    if (n != len) {
        rec_abort(r, ERR_WRITE_FAILED);
        return;
    }
    r->frames++;
    r->bytes += len;
    s_g.frames = r->frames;
    if (dt > r->max_write_us) r->max_write_us = dt;
    if (dt > 100000) r->slow_writes++;

    // Flush to the card about once per second
    if (r->frames % RECORD_FPS == 0) {
        t0 = esp_timer_get_time();
        fflush(r->f);
        fsync(fileno(r->f));
        dt = esp_timer_get_time() - t0;
        if (dt > r->max_sync_us) r->max_sync_us = dt;
    }
}

// ---------------------------------------------------------------------------
// Camera task: owns the camera, the encoder, and the file
// ---------------------------------------------------------------------------
static void camera_task(void *arg)
{
    (void)arg;
    rec_t r;
    memset(&r, 0, sizeof(r));
    const int64_t interval_us = 1000000LL / RECORD_FPS;
    uint32_t warm = 0;

    while (1) {
        // 1) Button events
        int evt;
        while (xQueueReceive(s_evt_q, &evt, 0) == pdTRUE) {
            if (evt == EVT_TOGGLE) {
                if (s_g.state == ST_IDLE || s_g.state == ST_SAVED) {
                    rec_start(&r);
                } else if (s_g.state == ST_RECORDING) {
                    rec_stop(&r);
                }
                // In WARMUP, SAVING and ERROR the press is ignored
            }
        }

        // 2) Timed return from the SAVED / ERROR screens
        if ((s_g.state == ST_SAVED || s_g.state == ST_ERROR) &&
            esp_timer_get_time() >= s_g.until_us) {
            s_g.state = ST_IDLE;
        }

        // 3) Wait for the next frame (this paces the loop)
        struct v4l2_buffer cap_buf;
        if (cap_dequeue(&s_cam, &cap_buf) != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        if (s_g.state == ST_WARMUP) {
            if (++warm >= WARMUP_FRAMES) {
                s_g.state = ST_IDLE;
                ESP_LOGI(TAG, "camera warm, ready to record");
            }
        }

        // 4) Decide whether this frame is written
        bool encode = false;
        if (s_g.state == ST_RECORDING) {
            int64_t now = esp_timer_get_time();
            if (now >= r.next_due_us) {
                encode = true;
                r.next_due_us += interval_us;
                if (r.next_due_us < now) {          // fell behind, restart the schedule
                    r.next_due_us = now + interval_us;
                    r.late_resets++;
                }
            }
        }

        if (!encode) {
            cap_queue(&s_cam, &cap_buf);
            continue;
        }

        size_t jlen = 0;
        if (encode_frame(&s_cam, &cap_buf, &jlen) != ESP_OK) {
            rec_abort(&r, ERR_ENCODER);
            continue;
        }
        rec_write(&r, s_cam.m2m_cap_buffer, jlen);
        jpeg_return(&s_cam);
    }
}

// ---------------------------------------------------------------------------
// OLED task: draws the current state a couple of times a second
// ---------------------------------------------------------------------------
static void ui_render(void)
{
    char l1[24], l2[24];
    state_t st = s_g.state;
    int64_t now = esp_timer_get_time();

    oled_clear();
    switch (st) {
    case ST_WARMUP:
        oled_text(0, 0, "WARMING UP", 2);
        oled_text(0, 20, "CAMERA STARTING", 1);
        break;
    case ST_IDLE:
        oled_text(0, 0, "READY", 2);
        oled_text(0, 20, "HOLD BUTTON TO REC", 1);
        break;
    case ST_RECORDING: {
        int sec = (int)((now - s_g.rec_start_us) / 1000000);
        snprintf(l1, sizeof(l1), "%02d:%02d:%02d", sec / 3600, (sec / 60) % 60, sec % 60);
        snprintf(l2, sizeof(l2), "RECORDING %lu", (unsigned long)s_g.frames);
        oled_text(0, 0, l1, 2);
        oled_text(0, 20, l2, 1);
        break;
    }
    case ST_SAVING:
        oled_text(0, 0, "SAVING...", 2);
        oled_text(0, 20, "DO NOT REMOVE", 1);
        break;
    case ST_SAVED:
        snprintf(l2, sizeof(l2), "REC%04d.MJP", s_g.file_idx);
        oled_text(0, 0, "SAVED", 2);
        oled_text(0, 20, l2, 1);
        break;
    case ST_ERROR:
        snprintf(l2, sizeof(l2), "E%d", s_g.err_code);
        oled_text(0, 0, "ERROR", 2);
        oled_text(0, 20, l2, 1);
        break;
    }
    oled_flush();
}

static void ui_task(void *arg)
{
    (void)arg;
    while (1) {
        ui_render();
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

// ---------------------------------------------------------------------------
void app_main(void)
{
    s_evt_q = xQueueCreate(8, sizeof(int));
    assert(s_evt_q);

    // Camera pipeline (this also creates the I2C bus on GPIO7/GPIO8)
    ESP_ERROR_CHECK(example_video_init());
    ESP_ERROR_CHECK(cam_init(&s_cam));

    // SD card (the example's helper: 1-bit mode, 20 MHz)
    ESP_ERROR_CHECK(example_mount_fatfs_to_mmc(&s_cam.fatfs));

    // OLED on the same I2C bus as the camera
    i2c_master_bus_handle_t bus = NULL;
    esp_err_t err = i2c_master_get_bus_handle(I2C_NUM_0, &bus);
    if (err == ESP_OK && oled_init(bus) == ESP_OK) {
        xTaskCreate(ui_task, "ui", 4096, NULL, 3, NULL);
        ESP_LOGI(TAG, "OLED running on the shared I2C bus");
    } else {
        ESP_LOGW(TAG, "OLED not available (bus handle: %s); running without display",
                 esp_err_to_name(err));
    }

    // Button
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));

    // Start streaming and the camera task
    cam_stream_on(&s_cam);
    xTaskCreate(camera_task, "camera", 8192, NULL, 5, NULL);
    ESP_LOGI(TAG, "streaming; warming up for %d frames", WARMUP_FRAMES);

    // Button loop: a long press toggles recording
    bool stable_pressed = false, last_raw = false, long_fired = false;
    int same_count = 0;
    int64_t press_start_us = 0;

    while (1) {
        bool raw = (gpio_get_level(BUTTON_GPIO) == 0);
        int64_t now = esp_timer_get_time();

        if (raw == last_raw) {
            if (same_count < DEBOUNCE_SAMPLES) same_count++;
        } else {
            last_raw = raw;
            same_count = 1;
        }

        if (same_count >= DEBOUNCE_SAMPLES && raw != stable_pressed) {
            stable_pressed = raw;
            if (stable_pressed) {
                press_start_us = now;
                long_fired = false;
            } else if (!long_fired) {
                ESP_LOGI(TAG, "short press ignored");
            }
        }

        if (stable_pressed && !long_fired &&
            (now - press_start_us) >= (int64_t)LONG_PRESS_MS * 1000) {
            long_fired = true;
            int evt = EVT_TOGGLE;
            xQueueSend(s_evt_q, &evt, 0);
            ESP_LOGI(TAG, "long press");
        }

        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}
