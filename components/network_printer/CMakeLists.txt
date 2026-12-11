idf_component_register(
    SRCS
        "printer_mdns.c"
        "printer.c"
        "printer_upnp.c"
        "tcp_9100.c"
    INCLUDE_DIRS "."
    REQUIRES mdns esp_http_server wifi_manager 
)
