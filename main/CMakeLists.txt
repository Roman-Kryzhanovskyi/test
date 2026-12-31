idf_component_register(
    SRCS
        "main.c"
    INCLUDE_DIRS "."
    REQUIRES
        network_printer
        wifi_manager
        nvs_flash
        esp_wifi
        esp_netif
        esp_http_server
        mdns
        lwip
        joltwallet__littlefs
        driver
)

littlefs_create_partition_image(storage ../web FLASH_IN_PROJECT)
