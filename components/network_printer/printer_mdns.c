#include "printer_mdns.h"

static const char *TAG = "mDNS";

#if (MDNS_ENABLE)

static bool s_mdns_started = false;

#define _STR(x) #x
#define STR(x)  _STR(x)

esp_err_t mdns_start(bool hpgl_enabled, bool grbl_enabled)
{
    if (s_mdns_started) {
        ESP_LOGW(TAG, "Сервіс вже запущено");
        return ESP_OK;
    }

    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mdns_init: %s", esp_err_to_name(err));
        return err;
    }

    err = mdns_hostname_set(MDNS_HOSTNAME);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "hostname_set: %s", esp_err_to_name(err));
        mdns_free();
        return err;
    }
    ESP_LOGI(TAG, "hostname: %s.local", MDNS_HOSTNAME);

    static mdns_txt_item_t hpgl_txt_data[] = {
        {"txtvers", "1"},
        {"qtotal", "1"},
        {"ty", MANUFACTURER " " MODEL_NAME},
        {"product", "(HPGL Plotter)"},
        {"pdl", MDNS_PRINTER_PDL_VALUE},
        {"note", "HPGL stream converted to GRBL G-code"},
        {"adminurl", "http://" MDNS_HOSTNAME ".local:" STR(HTTP_PORT) "/"}
    };

    static mdns_txt_item_t grbl_txt_data[] = {
        {"txtvers", "1"},
        {"protovers", "1"},
        {"proto", MDNS_GRBL_PROTOCOL},
        {"formats", MDNS_GRBL_FORMATS},
        {"note", "Direct GRBL G-code control"}
    };

    if (hpgl_enabled) {
        err = mdns_service_add(
            DEVICE_NAME,
            MDNS_PRINTER_SERVICE_TYPE,
            MDNS_SERVICE_PROTO,
            PRINT_PORT,
            hpgl_txt_data,
            sizeof(hpgl_txt_data) / sizeof(hpgl_txt_data[0])
        );

        if (err != ESP_OK) {
            ESP_LOGE(TAG, "HPGL service: %s", esp_err_to_name(err));
            mdns_free();
            return err;
        }
        ESP_LOGI(TAG, "Оголошено HPGL-сервіс на TCP/%u", PRINT_PORT);
    }

    if (grbl_enabled) {
        err = mdns_service_add(
            DEVICE_NAME,
            MDNS_GRBL_SERVICE_TYPE,
            MDNS_SERVICE_PROTO,
            GRBL_PORT,
            grbl_txt_data,
            sizeof(grbl_txt_data) / sizeof(grbl_txt_data[0])
        );

        if (err != ESP_OK) {
            ESP_LOGE(TAG, "GRBL service: %s", esp_err_to_name(err));
            mdns_free();
            return err;
        }
        ESP_LOGI(TAG, "Оголошено GRBL-сервіс на TCP/%u", GRBL_PORT);
    }

    err = mdns_service_add("Plotter Web", "_http", "_tcp", HTTP_PORT, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Web service: %s", esp_err_to_name(err));
        mdns_free();
        return err;
    }
    ESP_LOGI(TAG, "Оголошено Web сервіс на HTTP:%u", HTTP_PORT);

    s_mdns_started = true;
    return ESP_OK;
}
void mdns_stop(void){
    if (s_mdns_started) {
        mdns_free();
    }
    s_mdns_started = false;
}

#else  // MDNS_ENABLE = 0

esp_err_t mdns_start(bool hpgl_enabled, bool grbl_enabled)
{
    (void)hpgl_enabled;
    (void)grbl_enabled;
    ESP_LOGW(TAG, "mDNS вимкнено конфігурацією");
    return ESP_ERR_NOT_SUPPORTED;
}

void mdns_stop(void){}
#endif /* mDNS service end */
