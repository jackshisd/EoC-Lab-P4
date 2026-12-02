// SSD1306 OLED test (I2C, no external components).
// Shows a running HH:MM:SS timer on line 1 and alternates RECORDING / PAUSED
// on line 2 every 5 seconds, previewing the real recording screens.
//
// Wiring: SDA = GPIO7, SCL = GPIO8, VCC = 3V3, GND = GND.
//
// Settings you may need to change (see the defines below):
//   OLED_H    32 for a 0.91" module, 64 for a 0.96" module
//   OLED_FLIP 1 if the picture is upside down
//   OLED_ADDR 0x3D if the scan showed 0x3D instead of 0x3C

#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

#define I2C_SDA_GPIO 7
#define I2C_SCL_GPIO 8

#define OLED_ADDR    0x3C
#define OLED_W       128
#define OLED_H       32            // 32 for 128x32, 64 for 128x64
#define OLED_PAGES   (OLED_H / 8)
#define OLED_FLIP    0             // set to 1 if the image is upside down

static const char *TAG = "oled_test";

static i2c_master_dev_handle_t s_dev;
static uint8_t s_fb[OLED_W * OLED_PAGES];   // framebuffer, one byte = 8 vertical pixels

// ---------------------------------------------------------------------------
// Low-level SSD1306 access
// ---------------------------------------------------------------------------
static esp_err_t oled_cmd(const uint8_t *cmds, size_t n)
{
    uint8_t buf[16];
    if (n > sizeof(buf) - 1) {
        return ESP_ERR_INVALID_SIZE;
    }
    buf[0] = 0x00;                       // control byte: command
    memcpy(&buf[1], cmds, n);
    return i2c_master_transmit(s_dev, buf, n + 1, 100);
}

static void oled_init(void)
{
    const uint8_t init_seq[][3] = {
        {0xAE, 0, 0},                                    // display off
        {0xD5, 0x80, 0},                                 // clock divide
        {0xA8, OLED_H - 1, 0},                           // multiplex ratio
        {0xD3, 0x00, 0},                                 // display offset
        {0x40, 0, 0},                                    // start line 0
        {0x8D, 0x14, 0},                                 // charge pump on
        {0x20, 0x00, 0},                                 // horizontal addressing mode
        {OLED_FLIP ? 0xA0 : 0xA1, 0, 0},                 // segment remap
        {OLED_FLIP ? 0xC0 : 0xC8, 0, 0},                 // COM scan direction
        {0xDA, (OLED_H == 32) ? 0x02 : 0x12, 0},         // COM pins
        {0x81, 0x8F, 0},                                 // contrast
        {0xD9, 0xF1, 0},                                 // pre-charge
        {0xDB, 0x40, 0},                                 // VCOM detect
        {0xA4, 0, 0},                                    // follow RAM
        {0xA6, 0, 0},                                    // normal (not inverted)
        {0xAF, 0, 0},                                    // display on
    };
    // Number of bytes in each command (command byte plus its argument, if any)
    const uint8_t len[] = {1, 2, 2, 2, 1, 2, 2, 1, 1, 2, 2, 2, 2, 1, 1, 1};

    for (size_t i = 0; i < sizeof(len); i++) {
        ESP_ERROR_CHECK(oled_cmd(init_seq[i], len[i]));
    }
}

static void oled_flush(void)
{
    const uint8_t col[] = {0x21, 0, OLED_W - 1};
    const uint8_t pag[] = {0x22, 0, OLED_PAGES - 1};
    oled_cmd(col, sizeof(col));
    oled_cmd(pag, sizeof(pag));

    uint8_t chunk[1 + OLED_W];
    chunk[0] = 0x40;                     // control byte: data
    for (int p = 0; p < OLED_PAGES; p++) {
        memcpy(&chunk[1], &s_fb[p * OLED_W], OLED_W);
        i2c_master_transmit(s_dev, chunk, sizeof(chunk), 100);
    }
}

// ---------------------------------------------------------------------------
// Tiny 5x7 font (uppercase letters, digits, a few symbols). Each glyph is 5
// column bytes, bit 0 = top row.
// ---------------------------------------------------------------------------
static const char GLYPH_CHARS[] = " .:-/!0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const uint8_t GLYPH_DATA[][5] = {
    {0x00, 0x00, 0x00, 0x00, 0x00}, // space
    {0x00, 0x60, 0x60, 0x00, 0x00}, // .
    {0x00, 0x36, 0x36, 0x00, 0x00}, // :
    {0x08, 0x08, 0x08, 0x08, 0x08}, // -
    {0x20, 0x10, 0x08, 0x04, 0x02}, // /
    {0x00, 0x00, 0x5F, 0x00, 0x00}, // !
    {0x3E, 0x51, 0x49, 0x45, 0x3E}, // 0
    {0x00, 0x42, 0x7F, 0x40, 0x00}, // 1
    {0x42, 0x61, 0x51, 0x49, 0x46}, // 2
    {0x21, 0x41, 0x45, 0x4B, 0x31}, // 3
    {0x18, 0x14, 0x12, 0x7F, 0x10}, // 4
    {0x27, 0x45, 0x45, 0x45, 0x39}, // 5
    {0x3C, 0x4A, 0x49, 0x49, 0x30}, // 6
    {0x01, 0x71, 0x09, 0x05, 0x03}, // 7
    {0x36, 0x49, 0x49, 0x49, 0x36}, // 8
    {0x06, 0x49, 0x49, 0x29, 0x1E}, // 9
    {0x7E, 0x11, 0x11, 0x11, 0x7E}, // A
    {0x7F, 0x49, 0x49, 0x49, 0x36}, // B
    {0x3E, 0x41, 0x41, 0x41, 0x22}, // C
    {0x7F, 0x41, 0x41, 0x22, 0x1C}, // D
    {0x7F, 0x49, 0x49, 0x49, 0x41}, // E
    {0x7F, 0x09, 0x09, 0x09, 0x01}, // F
    {0x3E, 0x41, 0x49, 0x49, 0x7A}, // G
    {0x7F, 0x08, 0x08, 0x08, 0x7F}, // H
    {0x00, 0x41, 0x7F, 0x41, 0x00}, // I
    {0x20, 0x40, 0x41, 0x3F, 0x01}, // J
    {0x7F, 0x08, 0x14, 0x22, 0x41}, // K
    {0x7F, 0x40, 0x40, 0x40, 0x40}, // L
    {0x7F, 0x02, 0x0C, 0x02, 0x7F}, // M
    {0x7F, 0x04, 0x08, 0x10, 0x7F}, // N
    {0x3E, 0x41, 0x41, 0x41, 0x3E}, // O
    {0x7F, 0x09, 0x09, 0x09, 0x06}, // P
    {0x3E, 0x41, 0x51, 0x21, 0x5E}, // Q
    {0x7F, 0x09, 0x19, 0x29, 0x46}, // R
    {0x46, 0x49, 0x49, 0x49, 0x31}, // S
    {0x01, 0x01, 0x7F, 0x01, 0x01}, // T
    {0x3F, 0x40, 0x40, 0x40, 0x3F}, // U
    {0x1F, 0x20, 0x40, 0x20, 0x1F}, // V
    {0x3F, 0x40, 0x38, 0x40, 0x3F}, // W
    {0x63, 0x14, 0x08, 0x14, 0x63}, // X
    {0x07, 0x08, 0x70, 0x08, 0x07}, // Y
    {0x61, 0x51, 0x49, 0x45, 0x43}, // Z
};

static void fb_clear(void)
{
    memset(s_fb, 0, sizeof(s_fb));
}

static void fb_pixel(int x, int y)
{
    if (x < 0 || x >= OLED_W || y < 0 || y >= OLED_H) {
        return;
    }
    s_fb[(y / 8) * OLED_W + x] |= (uint8_t)(1u << (y % 8));
}

static void fb_char(int x, int y, char c, int scale)
{
    const char *p = strchr(GLYPH_CHARS, toupper((unsigned char)c));
    int idx = (p && c) ? (int)(p - GLYPH_CHARS) : 0;
    for (int col = 0; col < 5; col++) {
        for (int row = 0; row < 7; row++) {
            if (GLYPH_DATA[idx][col] & (1u << row)) {
                for (int dx = 0; dx < scale; dx++) {
                    for (int dy = 0; dy < scale; dy++) {
                        fb_pixel(x + col * scale + dx, y + row * scale + dy);
                    }
                }
            }
        }
    }
}

static void fb_text(int x, int y, const char *s, int scale)
{
    for (; *s; s++) {
        fb_char(x, y, *s, scale);
        x += 6 * scale;                  // 5 pixel glyph plus 1 pixel gap
    }
}

// ---------------------------------------------------------------------------
void app_main(void)
{
    i2c_master_bus_handle_t bus = NULL;
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = I2C_SDA_GPIO,
        .scl_io_num = I2C_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &bus));

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = OLED_ADDR,
        .scl_speed_hz = 400000,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &dev_cfg, &s_dev));

    oled_init();
    ESP_LOGI(TAG, "OLED initialized (%dx%d at 0x%02X)", OLED_W, OLED_H, OLED_ADDR);

    int sec = 0;
    while (1) {
        char timer[16];
        snprintf(timer, sizeof(timer), "%02d:%02d:%02d", sec / 3600, (sec / 60) % 60, sec % 60);
        bool paused = ((sec / 5) % 2) == 1;

        fb_clear();
        fb_text(0, 0, timer, 2);                               // big timer
        fb_text(0, 18, paused ? "PAUSED" : "RECORDING", 1);    // status line
        oled_flush();

        sec++;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
