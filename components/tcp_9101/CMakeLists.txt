idf_component_register(
    SRCS
        "tcp_9101.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES
        grbl
        esp_common
        lwip
        log
)
