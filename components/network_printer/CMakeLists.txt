idf_component_register(
    SRCS
        "printer_mdns.c"
        "printer_upnp.c"
        "printer.c"
    INCLUDE_DIRS "."
    REQUIRES
        mdns
        esp_http_server
        wifi_manager
        lwip
)
