idf_component_register(SRCS "session.c"
                       INCLUDE_DIRS "include"
                       REQUIRES app_state
                       PRIV_REQUIRES errors logger timebase)