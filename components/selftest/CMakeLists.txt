idf_component_register(SRCS "selftest.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES errors timebase logger board app_state input display
                                     session storage media_buffer writer video_capture)