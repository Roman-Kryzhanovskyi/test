#include "printer.h"
#include "wifi_manager.h"
#include <stdlib.h>
#include <string.h>



esp_err_t printer_start(void)
{
    static const char *TAG = "PRINTER";
    esp_err_t err = mdns_start();
    if (err != ESP_OK) {
            ESP_LOGE(TAG, "Помилка запуску mDNS сервісу: %s", esp_err_to_name(err));
            return err;
        }
    ESP_LOGI(TAG, "Сервіс mDNS запущено: %s", esp_err_to_name(err));

    err = upnp_start();
    if (err != ESP_OK) {
            ESP_LOGE(TAG, "Помилка запуску UPnP сервісу: %s", esp_err_to_name(err));
            return err;
        }
    ESP_LOGI(TAG, "Сервіс UPnP запущено");

    return ESP_OK;
}

