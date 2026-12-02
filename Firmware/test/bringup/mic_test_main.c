// ICS-43434 microphone test.
//
// The ESP32-P4 is the I2S master (BCLK + WS), the mic(s) send data back.
// Every 0.25 s it prints the AC level of the left and right I2S slots in dBFS,
// with a text bar for each.
//
// Wiring (3.3 V only):
//   BCLK = GPIO20, WS/LRCL = GPIO21, DOUT -> data in = GPIO22
//   Mic with SEL tied to GND  -> LEFT slot
//   Mic with SEL tied to 3V3  -> RIGHT slot (Step 5)
//
// No MCLK is needed for these mics.

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include "esp_log.h"

#define MIC_BCLK_GPIO   20
#define MIC_WS_GPIO     21
#define MIC_DIN_GPIO    22

#define SAMPLE_RATE_HZ  48000
#define READ_FRAMES     480                      // frames per read (one frame = L + R sample)
#define WINDOW_FRAMES   (SAMPLE_RATE_HZ / 4)     // report every 0.25 s
#define WARMUP_FRAMES   (SAMPLE_RATE_HZ / 2)     // ignore the first 0.5 s while the mic wakes up

#define BAR_WIDTH       30
#define BAR_MIN_DB      (-90.0)
#define BAR_MAX_DB      (-20.0)

static const char *TAG = "mic_test";

static int32_t s_buf[READ_FRAMES * 2];

// ---------------------------------------------------------------------------
// Level accumulator for one channel
// ---------------------------------------------------------------------------
typedef struct {
    int64_t sum;
    int64_t sumsq;
    int32_t mn;
    int32_t mx;
} acc_t;

static void acc_reset(acc_t *a)
{
    a->sum = 0;
    a->sumsq = 0;
    a->mn = INT32_MAX;
    a->mx = INT32_MIN;
}

static void acc_add(acc_t *a, int32_t x)
{
    a->sum += x;
    a->sumsq += (int64_t)x * x;
    if (x < a->mn) a->mn = x;
    if (x > a->mx) a->mx = x;
}

// AC RMS (DC offset removed) in dBFS, where full scale is a 24-bit sample.
static double acc_dbfs(const acc_t *a, int64_t n)
{
    double mean = (double)a->sum / (double)n;
    double var = (double)a->sumsq / (double)n - mean * mean;
    if (var < 1.0) {
        var = 1.0;
    }
    return 20.0 * log10(sqrt(var) / 8388608.0);
}

static void make_bar(char *out, double db)
{
    double frac = (db - BAR_MIN_DB) / (BAR_MAX_DB - BAR_MIN_DB);
    int len = (int)(frac * BAR_WIDTH);
    if (len < 0) len = 0;
    if (len > BAR_WIDTH) len = BAR_WIDTH;
    for (int i = 0; i < BAR_WIDTH; i++) {
        out[i] = (i < len) ? '#' : '.';
    }
    out[BAR_WIDTH] = '\0';
}

static void print_levels(const acc_t *l, const acc_t *r, int64_t n)
{
    double dl = acc_dbfs(l, n);
    double dr = acc_dbfs(r, n);
    char bl[BAR_WIDTH + 1], br[BAR_WIDTH + 1];
    make_bar(bl, dl);
    make_bar(br, dr);

    const char *fl = (l->mn == l->mx) ? " FLAT" : "";
    const char *fr = (r->mn == r->mx) ? " FLAT" : "";

    printf("L %6.1f dBFS [%s]%s   R %6.1f dBFS [%s]%s\n", dl, bl, fl, dr, br, fr);
}

// ---------------------------------------------------------------------------
void app_main(void)
{
    i2s_chan_handle_t rx = NULL;

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 8;
    chan_cfg.dma_frame_num = 240;
    ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, NULL, &rx));

    i2s_std_config_t std_cfg = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = MIC_BCLK_GPIO,
            .ws   = MIC_WS_GPIO,
            .dout = I2S_GPIO_UNUSED,
            .din  = MIC_DIN_GPIO,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv   = false,
            },
        },
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx, &std_cfg));
    ESP_ERROR_CHECK(i2s_channel_enable(rx));

    ESP_LOGI(TAG, "I2S running: %d Hz, 32-bit slots, BCLK=GPIO%d WS=GPIO%d DIN=GPIO%d",
             SAMPLE_RATE_HZ, MIC_BCLK_GPIO, MIC_WS_GPIO, MIC_DIN_GPIO);
    ESP_LOGI(TAG, "BCLK = %d Hz. Make some noise near the mic.", SAMPLE_RATE_HZ * 64);

    acc_t accL, accR;
    acc_reset(&accL);
    acc_reset(&accR);
    int64_t window_frames = 0;
    int64_t warm = 0;

    while (1) {
        size_t bytes_read = 0;
        esp_err_t err = i2s_channel_read(rx, s_buf, sizeof(s_buf), &bytes_read, 1000);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "i2s read error: %s", esp_err_to_name(err));
            continue;
        }

        size_t frames = bytes_read / (2 * sizeof(int32_t));
        for (size_t f = 0; f < frames; f++) {
            // Mic data is 24-bit, left-aligned in the 32-bit slot, so shift right by 8.
            int32_t l = s_buf[2 * f]     >> 8;
            int32_t r = s_buf[2 * f + 1] >> 8;

            if (warm < WARMUP_FRAMES) {
                warm++;
                continue;
            }

            acc_add(&accL, l);
            acc_add(&accR, r);
            window_frames++;

            if (window_frames >= WINDOW_FRAMES) {
                print_levels(&accL, &accR, window_frames);
                acc_reset(&accL);
                acc_reset(&accR);
                window_frames = 0;
            }
        }
    }
}
