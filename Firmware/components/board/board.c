#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "driver/gpio.h"
#include "board.h"

static const char *TAG = "board";

static i2c_master_bus_handle_t s_bus;

// ---------------------------------------------------------------------------
// Pin table (generated from BOARD_PIN_LIST)
// ---------------------------------------------------------------------------
typedef struct {
    const char *name;
    int         gpio;
    const char *what;
} board_pin_t;

static const board_pin_t s_pins[] = {
#define X(name, gpio, what) { #name, gpio, what },
    BOARD_PIN_LIST(X)
#undef X
};

#define PIN_COUNT (sizeof(s_pins) / sizeof(s_pins[0]))

// GPIOs the ESP32-P4 devkit already uses for other things. Devkit only: the custom board
// will have its own list.
static const struct {
    int         gpio;
    const char *what;
} s_devkit_reserved[] = {
    { 24, "USB D- (DM)" },
    { 25, "USB D+ (DP)" },
    { 37, "console UART" },
    { 38, "console UART" },
};

#define RESERVED_COUNT (sizeof(s_devkit_reserved) / sizeof(s_devkit_reserved[0]))

int board_selftest(void)
{
    int problems = 0;

    for (size_t i = 0; i < PIN_COUNT; i++) {
        const board_pin_t *a = &s_pins[i];

        if (!GPIO_IS_VALID_GPIO(a->gpio)) {
            ESP_LOGE(TAG, "selftest: %s uses GPIO%d, which is not a valid GPIO on this chip",
                     a->name, a->gpio);
            problems++;
        }

        for (size_t j = i + 1; j < PIN_COUNT; j++) {
            if (s_pins[j].gpio == a->gpio) {
                ESP_LOGE(TAG, "selftest: %s and %s both use GPIO%d", a->name, s_pins[j].name, a->gpio);
                problems++;
            }
        }

        for (size_t r = 0; r < RESERVED_COUNT; r++) {
            if (s_devkit_reserved[r].gpio == a->gpio) {
                ESP_LOGE(TAG, "selftest: %s uses GPIO%d, which the devkit uses for %s",
                         a->name, a->gpio, s_devkit_reserved[r].what);
                problems++;
            }
        }
    }
    return problems;
}

// ---------------------------------------------------------------------------
// I2C bus
// ---------------------------------------------------------------------------
esp_err_t board_init(void)
{
    if (s_bus != NULL) {
        return ESP_OK;
    }

    i2c_master_bus_config_t cfg = {
        .i2c_port = BOARD_I2C_PORT,
        .sda_io_num = BOARD_I2C_SDA_GPIO,
        .scl_io_num = BOARD_I2C_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    esp_err_t err = i2c_new_master_bus(&cfg, &s_bus);
    if (err != ESP_OK) {
        s_bus = NULL;
        ESP_LOGE(TAG, "I2C bus init failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "I2C bus ready: SDA=GPIO%d SCL=GPIO%d", BOARD_I2C_SDA_GPIO, BOARD_I2C_SCL_GPIO);
    return ESP_OK;
}

i2c_master_bus_handle_t board_i2c_bus(void)
{
    return s_bus;
}

bool board_i2c_probe(uint8_t addr)
{
    if (s_bus == NULL) {
        return false;
    }
    return i2c_master_probe(s_bus, addr, 50) == ESP_OK;
}

size_t board_i2c_scan(uint8_t *addrs, size_t max)
{
    size_t n = 0;
    if (s_bus == NULL || addrs == NULL) {
        return 0;
    }
    for (uint8_t addr = 0x08; addr < 0x78 && n < max; addr++) {
        if (board_i2c_probe(addr)) {
            addrs[n++] = addr;
        }
    }
    return n;
}

const char *board_i2c_describe(uint8_t addr)
{
    switch (addr) {
    case BOARD_I2C_ADDR_OLED:   return "OLED";
    case BOARD_I2C_ADDR_CAMERA: return "OV5647 camera sensor";
    case 0x18:                  return "ES8311 audio codec (devkit)";
    case 0x0C:                  return "unknown (maybe the camera module)";
    default:                    return "unknown";
    }
}