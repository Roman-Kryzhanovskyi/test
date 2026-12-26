idf_component_register(
    SRCS
        "net_sniffer.c"
        "main.c"
    INCLUDE_DIRS "."
    REQUIRES
        network_printer wifi_manager
        nvs_flash
        esp_wifi
        esp_netif
        esp_http_server
        mdns
        lwip
        joltwallet__littlefs
)

littlefs_create_partition_image(storage ../web FLASH_IN_PROJECT)
