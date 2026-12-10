#include "printer.h"

#include "esp_log.h"
#include "mdns_printer.h"
#include "upnp.h"

static const char *TAG = "PRINTER";

esp_err_t printer_start(void)
{
    esp_err_t err;

    err = mdns_printer_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Помилка запуску mDNS: %s", esp_err_to_name(err));
        return err;
    }

    err = upnp_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Помилка запуску UPnP: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "Мережеві служби принтера запущено");
    return ESP_OK;
}

esp_err_t printer_register_http_handlers(httpd_handle_t server)
{
    if (server == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    return upnp_register_http_handlers(server);
}
