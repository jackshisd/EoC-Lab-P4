idf_component_register(SRCS "input.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_driver_gpio app_state errors logger timebase)