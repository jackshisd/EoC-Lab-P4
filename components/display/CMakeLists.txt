idf_component_register(SRCS "display.c" "oled.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_i2c
                       PRIV_REQUIRES board app_state errors logger timebase)