idf_component_register(SRCS "main.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES board errors logger app_state session storage writer
                                     input display selftest video_capture)