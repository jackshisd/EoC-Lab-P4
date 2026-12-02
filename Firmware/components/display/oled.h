#pragma once

#include "esp_err.h"
#include "driver/i2c_master.h"

// Minimal SSD1306 (128x32) text driver. Uses an I2C bus that already exists,
// because the camera's control bus and the OLED share GPIO7 / GPIO8.

esp_err_t oled_init(i2c_master_bus_handle_t bus);
void      oled_clear(void);
void      oled_text(int x, int y, const char *s, int scale);
esp_err_t oled_flush(void);
void      oled_fill_rect(int x, int y, int w, int h);