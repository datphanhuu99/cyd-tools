idf_component_register(SRCS "cyd_link.c"
                       INCLUDE_DIRS "include"
                       REQUIRES cyd_fwstore
                       PRIV_REQUIRES driver cyd_sys)
