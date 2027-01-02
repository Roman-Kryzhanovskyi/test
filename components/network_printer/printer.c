#include "printer.h"
#include "wifi_manager.h"
#include <stdlib.h>
#include <string.h>



esp_err_t printer_start(httpd_handle_t http_server,
                         bool hpgl_enabled,
                         bool grbl_enabled)
{
    static const char *TAG = "PRINTER";
    if (!http_server) return ESP_ERR_INVALID_ARG;

    bool discovery_started = false;
    esp_err_t upnp_err = ESP_ERR_NOT_SUPPORTED;

    if (hpgl_enabled) {
        upnp_err = upnp_start(http_server);
        if (upnp_err == ESP_OK) {
            discovery_started = true;
        } else {
            ESP_LOGE(TAG, "UPnP discovery unavailable: %s", esp_err_to_name(upnp_err));
        }
    }

    /* Always start HTTP mDNS so plotter.local works even in recovery mode. */
    esp_err_t mdns_err = mdns_start(hpgl_enabled, grbl_enabled);
    if (mdns_err == ESP_OK) {
        discovery_started = true;
    } else {
        ESP_LOGE(TAG, "mDNS discovery unavailable: %s", esp_err_to_name(mdns_err));
    }

    if (discovery_started) return ESP_OK;
    return (mdns_err != ESP_OK) ? mdns_err : upnp_err;
}

void printer_stop(void){
    mdns_stop();
    upnp_stop();
};
