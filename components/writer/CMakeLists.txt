idf_component_register(SRCS "writer.c"
                       INCLUDE_DIRS "include"
                       REQUIRES media_buffer
                       PRIV_REQUIRES storage session app_state errors logger timebase)