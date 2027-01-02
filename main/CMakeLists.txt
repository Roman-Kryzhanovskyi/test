idf_component_register(
    SRCS
        "main.c"
        "web_server.c"
        "grbl_web.c"
        "console_web.c"
        "macros_web.c"
    INCLUDE_DIRS "."
    REQUIRES
        network_printer
        grbl
        tcp_9100
        tcp_9101
        wifi_manager
        nvs_flash
        esp_wifi
        esp_netif
        esp_http_server
        mdns
        lwip
        joltwallet__littlefs
        json
)

littlefs_create_partition_image(storage ../web FLASH_IN_PROJECT)
