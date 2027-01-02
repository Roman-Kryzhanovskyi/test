#include "printer.h"
#include "wifi_manager.h"
#include <stdlib.h>
#include <string.h>



esp_err_t printer_start(httpd_handle_t http_server)
{
    static const char *TAG = "PRINTER";
    if (!http_server) return ESP_ERR_INVALID_ARG;

    /* UPnP registers its HTTP routes first; only then may discovery begin. */
    esp_err_t err = upnp_start(http_server);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Помилка запуску UPnP сервісу: %s", esp_err_to_name(err));
        return err;
    }

    err = mdns_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Помилка запуску mDNS сервісу: %s", esp_err_to_name(err));
        (void)upnp_stop();
        return err;
    }

    return ESP_OK;
}

void printer_stop(void){
    mdns_stop();
    upnp_stop();
};
