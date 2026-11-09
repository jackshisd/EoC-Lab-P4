idf_component_register(SRCS "video_capture.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_i2c
                       PRIV_REQUIRES board esp_timer esp_mm media_buffer session app_state errors logger timebase)
# esp_video comes from idf_component.yml in this folder (manifest dependencies are added automatically)