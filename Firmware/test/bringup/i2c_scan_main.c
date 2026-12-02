// I2C bus scanner. Prints the address of every device that answers.
// SDA = GPIO7, SCL = GPIO8 (the pins labeled SDA/SCL on the board).

#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

#define I2C_SDA_GPIO 7
#define I2C_SCL_GPIO 8

static const char *TAG = "i2c_scan";

void app_main(void)
{
    i2c_master_bus_handle_t bus = NULL;
    i2c_master_bus_config_t cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = I2C_SDA_GPIO,
        .scl_io_num = I2C_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&cfg, &bus));

    while (1) {
        int found = 0;
        ESP_LOGI(TAG, "scanning SDA=GPIO%d SCL=GPIO%d ...", I2C_SDA_GPIO, I2C_SCL_GPIO);
        for (uint8_t addr = 0x08; addr < 0x78; addr++) {
            if (i2c_master_probe(bus, addr, 50) == ESP_OK) {
                ESP_LOGI(TAG, "  device found at 0x%02X", addr);
                found++;
            }
        }
        if (found == 0) {
            ESP_LOGW(TAG, "  no devices found");
        }
        ESP_LOGI(TAG, "scan done, %d device(s). Next scan in 3 s.", found);
        vTaskDelay(pdMS_TO_TICKS(3000));
    }
}
