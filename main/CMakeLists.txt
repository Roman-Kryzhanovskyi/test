idf_component_register(
    SRCS
        "wifi_manager.c"
        "wsd_printer.c"
        "printer_tcp.c"
        "net_sniffer.c"
        "main.c"
    INCLUDE_DIRS "."
    REQUIRES
        nvs_flash
        esp_wifi
        esp_netif
        esp_http_server
        mdns
        lwip
        spiffs
)

spiffs_create_partition_image(storage ../web FLASH_IN_PROJECT)
