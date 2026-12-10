#include "mdns_printer.h"

#include <stdbool.h>
#include "esp_log.h"
#include <mdns.h>

#if (MDNS_ENABLE)
static bool s_mdns_started = false;
#define _STR(x) #x
#define STR(x)  _STR(x)

esp_err_t mdns_printer_start(void)
{
    static const char *TAG = "mDNS";
    if (s_mdns_started) {
        ESP_LOGD(TAG, "Cервіс вже запущено");
        return ESP_OK;
    }

    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mdns_init: %s", esp_err_to_name(err));
        return err;
    }
    // ESP_LOGI(TAG, "mDNS init OK");

    err = mdns_hostname_set(MDNS_HOSTNAME);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mdns_hostname_set: %s", esp_err_to_name(err));
        mdns_free();
        return err;
    }
    // ESP_LOGI(TAG, "Hostname: %s.local", MDNS_HOSTNAME);

    err = mdns_instance_name_set(DEVICE_NAME);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mdns_instance_name_set: %s", esp_err_to_name(err));
        mdns_free();
        return err;
    }
    // ESP_LOGI(TAG, "Devicename: %s", DEVICE_NAME);

    static const mdns_txt_item_t hpgl_txt_data[] = {
        {"txtvers", "1"},                          // завжди перший ключ (версія TXT-запису)
        {"qtotal",  "1"},                           // кількість черг друку
        {"ty",      MANUFACTURER " " MODEL_NAME},   // назва моделі принтера для відображення користувачу
        // {"product", "(Text only)"},                // назва продукту в дужках для підбору драйвера/профілю
        {"product", "(HPGL Plotter)"},                // назва продукту в дужках для підбору драйвера/профілю
        {"pdl",     MDNS_PRINTER_PDL_VALUE},               // підтримувані формати друку (критично для старту завдання).
        {"note",    "HPGL stream converted to GRBL G-code" },
        {"adminurl", "http://" MDNS_HOSTNAME ".local:" STR(HTTP_PORT) "/"}
    };

    static const mdns_txt_item_t grbl_txt_data[] = {
        {"txtvers", "1"},
        // {"qtotal",  "1"},                           // кількість черг друку
        // {"pdl",     MDNS_GRBL_PDL_VALUE},               // підтримувані формати (критично для старту завдання).
        {"proto",   "grbl"},
        {"note",    "Direct GRBL G-code control"}
    };

    err = mdns_service_add(
        DEVICE_NAME,
        MDNS_PRINTER_SERVICE_TYPE,
        MDNS_SERVICE_PROTO,
        PRINT_PORT,
        (mdns_txt_item_t *)hpgl_txt_data,
        sizeof(hpgl_txt_data) / sizeof(hpgl_txt_data[0])
    );

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HPGL service: %s", esp_err_to_name(err));
        mdns_free();
        return err;
    }
    // ESP_LOGI(TAG, "Додано HPGL службу порт TCP/%u", PRINT_PORT);

    err = mdns_service_add(
        DEVICE_NAME,
        MDNS_GRBL_SERVICE_TYPE,
        MDNS_SERVICE_PROTO,
        GRBL_PORT,
        (mdns_txt_item_t *)grbl_txt_data,
        sizeof(grbl_txt_data) / sizeof(grbl_txt_data[0])
    );

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "GRBL service: %s", esp_err_to_name(err));
        mdns_free();
        return err;
    }
    // ESP_LOGI(TAG, "Додано GRBL  службу порт TCP/%u", GRBL_PORT);

    s_mdns_started = true;

    ESP_LOGI(TAG, "Run %s.local, "DEVICE_NAME" (HPGL)TCP/%u, (GRBL)TCP/%u",
             MDNS_HOSTNAME, PRINT_PORT, GRBL_PORT);

    return ESP_OK;
}
#else  // MDNS_ENABLE = 0
esp_err_t mdns_printer_start(void)
{
    ESP_LOGI("mDNS", "сервіс вимкнено конфігурацією");
    return ESP_OK;
}
#endif /* mDNS service end */