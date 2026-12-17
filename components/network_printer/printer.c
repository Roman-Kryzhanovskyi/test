#include "printer.h"
#include "wifi_manager.h"
#include <stdlib.h>
#include <string.h>



esp_err_t printer_start(httpd_handle_t http_server)
{
    static const char *TAG = "PRINTER";
    esp_err_t err = mdns_start();
    if (err != ESP_OK) {
            ESP_LOGE(TAG, "Помилка запуску mDNS сервісу: %s", esp_err_to_name(err));
            return err;
        }

    err = upnp_start(http_server);
    if (err != ESP_OK) {
            ESP_LOGE(TAG, "Помилка запуску UPnP сервісу: %s", esp_err_to_name(err));
            return err;
        }

    return ESP_OK;
}

void printer_stop(void){
    mdns_stop();
    upnp_stop();
};
