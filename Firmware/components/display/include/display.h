#pragma once

#include "esp_err.h"
#include "driver/i2c_master.h"

// The OLED status screen (SSD1306, 128x32). It only reads: a task copies the app_state
// status a few times a second and draws it. It never changes state, and if the display
// fails, recording is unaffected.
//
// Screens (see the design doc, section 8):
//   BOOT       WARMING UP / PLEASE WAIT (presses are held until it is done)
//   IDLE       READY, with a second line that rotates: hint, TIME NOT SET, last error.
//              READY / PRIVACY ON with pause bars while a pause is armed
//   USB mode   USB MODE / DRIVE MOUNTED
//   Blocked    E508 / EJECT TO RECORD (a few seconds after a refused start)
//   STARTING   STARTING
//   RECORDING  HH:MM:SS with a blinking dot and RECORDING, or two bars and PAUSED
//   STOPPING   SAVING... / DO NOT REMOVE (shown for at least 0.6 s)
//   Saved      SAVED / SESSION n and its length, for 3 s after a stop
//   ERROR      ERROR, then the code and name, alternating with the reboot hint
// A "!" marks a warning. Only unchanged screens are skipped, so the I2C bus stays quiet.

// Initialise the OLED on an existing I2C bus and start the display task.
esp_err_t display_init(i2c_master_bus_handle_t bus);