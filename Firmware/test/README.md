# Bring-up programs

These were used to check each piece of hardware on the breadboard. They are not built
by the main project (only `main/` and `components/` are). To run one, paste it into a
scratch ESP-IDF project, as before.

bringup/i2c_scan_main.c      finds I2C devices (OLED 0x3C, codec 0x18, camera 0x36)
bringup/oled_test_main.c     OLED text test
bringup/mic_test_main.c      ICS-43434 level meter
bringup/button_test_main.c   debounce and short/long press
bringup/sd_bench_snippet.c   SD write benchmark (paste into the IDF sdmmc example)
camera_recorder_jpeg/        first camera recorder (JPEG). Your H.264 version is newer:
                             copy it here in place of this one.
