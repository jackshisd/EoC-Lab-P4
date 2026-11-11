#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

// Board support: every pin number in one place, plus the shared I2C bus.
//
// Pins are for the ESP32-P4 devkit wiring used so far. When the custom board exists, this is
// the one file whose numbers change; no other component hard-codes a GPIO.
//
// The I2C bus is created here once (board_init) and shared by everything on SDA/SCL:
// the OLED now, the ES8388 contact codec and an RTC later.
//
// The camera's control bus (SCCB) uses the same I2C pair. board owns the bus: board_init runs
// first and video_capture hands this handle to esp_video (init_sccb = false), so esp_video
// never creates a bus of its own. The camera's reset and power-down pins are not wired on the
// devkit; if the custom board wires them, add them to the pin list and to video_config_t.

// ---------------------------------------------------------------------------
// Pin map
// ---------------------------------------------------------------------------
#define BOARD_I2C_PORT              I2C_NUM_0
#define BOARD_I2C_SDA_GPIO          7
#define BOARD_I2C_SCL_GPIO          8
#define BOARD_I2C_FREQ_HZ           100000      // the camera's control bus runs at 100 kHz

#define BOARD_REC_BUTTON_GPIO       33          // record: hold to start / stop. To GND, internal pull-up
#define BOARD_PRIVACY_BUTTON_GPIO   47          // privacy: press to pause / resume. To GND, internal pull-up

// Two ICS-43434 microphones, I2S controller A (P4 is master)
#define BOARD_MIC_BCLK_GPIO         20
#define BOARD_MIC_WS_GPIO           21
#define BOARD_MIC_DIN_GPIO          22

// ES8388 contact-mic board (not wired yet). I2S controller B listens to the same
// BCLK and WS as the mics, through jumpers from GPIO20 and GPIO21 to the two inputs below.
#define BOARD_CONTACT_MCLK_GPIO     23          // master clock out to the ES8388
#define BOARD_CONTACT_BCLK_IN_GPIO  26
#define BOARD_CONTACT_WS_IN_GPIO    27
#define BOARD_CONTACT_DIN_GPIO      32
#define BOARD_CONTACT_PWR_EN_GPIO   46          // power switch for the contact board

// SD card, SDMMC 4-bit. On the ESP32-P4 the slot pins go through the GPIO matrix, so they are
// assigned here and passed to the driver. These are the devkit's SD slot pins.
#define BOARD_SD_CLK_GPIO           43
#define BOARD_SD_CMD_GPIO           44
#define BOARD_SD_D0_GPIO            39
#define BOARD_SD_D1_GPIO            40
#define BOARD_SD_D2_GPIO            41
#define BOARD_SD_D3_GPIO            42
#define BOARD_SD_FREQ_KHZ           40000       // high speed. The benchmark gave 8.5 MB/s at 40 MHz
// SD I/O voltage: 1 = from the P4's on-chip LDO (the devkit powers the SD I/O from LDO channel 4),
// 0 = the SD_VREF pin is wired to 3.3 V, so no LDO is needed.
#define BOARD_SD_USE_ONCHIP_LDO     1
#define BOARD_SD_LDO_CHAN           4

// Every pin above, listed once so board_selftest() can check them.
//   name, GPIO, what it is for
#define BOARD_PIN_LIST(X) \
    X(I2C_SDA,        BOARD_I2C_SDA_GPIO,         "I2C data") \
    X(I2C_SCL,        BOARD_I2C_SCL_GPIO,         "I2C clock") \
    X(REC_BUTTON,     BOARD_REC_BUTTON_GPIO,      "record button") \
    X(PRIVACY_BUTTON, BOARD_PRIVACY_BUTTON_GPIO,  "privacy button") \
    X(MIC_BCLK,       BOARD_MIC_BCLK_GPIO,        "mic I2S bit clock") \
    X(MIC_WS,         BOARD_MIC_WS_GPIO,          "mic I2S word select") \
    X(MIC_DIN,        BOARD_MIC_DIN_GPIO,         "mic I2S data in") \
    X(CONTACT_MCLK,   BOARD_CONTACT_MCLK_GPIO,    "contact codec master clock") \
    X(CONTACT_BCLK_IN, BOARD_CONTACT_BCLK_IN_GPIO, "contact I2S bit clock in") \
    X(CONTACT_WS_IN,  BOARD_CONTACT_WS_IN_GPIO,   "contact I2S word select in") \
    X(CONTACT_DIN,    BOARD_CONTACT_DIN_GPIO,     "contact I2S data in") \
    X(CONTACT_PWR_EN, BOARD_CONTACT_PWR_EN_GPIO,  "contact board power switch") \
    X(SD_CLK,         BOARD_SD_CLK_GPIO,          "SD card clock") \
    X(SD_CMD,         BOARD_SD_CMD_GPIO,          "SD card command") \
    X(SD_D0,          BOARD_SD_D0_GPIO,           "SD card data 0") \
    X(SD_D1,          BOARD_SD_D1_GPIO,           "SD card data 1") \
    X(SD_D2,          BOARD_SD_D2_GPIO,           "SD card data 2") \
    X(SD_D3,          BOARD_SD_D3_GPIO,           "SD card data 3")

// ---------------------------------------------------------------------------
// I2C addresses
// ---------------------------------------------------------------------------
#define BOARD_I2C_ADDR_OLED         0x3C
#define BOARD_I2C_ADDR_CAMERA       0x36        // OV5647 sensor
// The ES8388 contact codec address is not defined yet. Check its strap pin setting.

// ---------------------------------------------------------------------------
// API
// ---------------------------------------------------------------------------

// Create the shared I2C bus. Safe to call more than once.
esp_err_t board_init(void);

// The shared bus handle, or NULL before board_init().
i2c_master_bus_handle_t board_i2c_bus(void);

// True if a device answers at this 7-bit address.
bool board_i2c_probe(uint8_t addr);

// Fill addrs with the address of every device that answers. Returns how many were found
// (at most max).
size_t board_i2c_scan(uint8_t *addrs, size_t max);

// Human-readable name for a known address, or "unknown".
const char *board_i2c_describe(uint8_t addr);

// Checks the pin map: duplicate pins, invalid GPIO numbers, and pins that the devkit already
// uses for something else (SD card, console, USB). Prints each problem and returns how many
// it found. 0 means the map is good.
int board_selftest(void);