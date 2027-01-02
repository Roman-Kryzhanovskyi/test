#include "printer.h"
#include "wifi_manager.h"
#include <stdlib.h>
#include <string.h>



esp_err_t printer_start(httpd_handle_t http_server)
{
    static const char *TAG = "PRINTER";
    if (!http_server) return ESP_ERR_INVALID_ARG;

    /* mDNS and SSDP are independent discovery mechanisms. A failure in one
       must not disable the other or the already-running HTTP/TCP services. */
    esp_err_t upnp_err = upnp_start(http_server);
    if (upnp_err != ESP_OK) {
        ESP_LOGE(TAG, "UPnP discovery unavailable: %s", esp_err_to_name(upnp_err));
    }

    esp_err_t mdns_err = mdns_start();
    if (mdns_err != ESP_OK) {
        ESP_LOGE(TAG, "mDNS discovery unavailable: %s", esp_err_to_name(mdns_err));
    }

    if (upnp_err == ESP_OK || mdns_err == ESP_OK) {
        return ESP_OK;
    }

    return upnp_err;
}

void printer_stop(void){
    mdns_stop();
    upnp_stop();
};
