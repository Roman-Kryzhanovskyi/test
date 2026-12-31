idf_component_register(
    SRCS
        "tcp_9100.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES
        driver
        lwip
)