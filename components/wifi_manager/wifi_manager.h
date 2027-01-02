#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include <stdbool.h>
#include <stdint.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include "esp_err.h"
#include "esp_http_server.h"
#include "esp_netif.h"

/* Налаштування Wi-Fi за замовчуванням. */
#define WIFI_MANAGER_AP_SSID "Plotter_Setup"
#define WIFI_MANAGER_AP_PASSWORD "12345678"
#define WIFI_MANAGER_MAX_STA_RETRIES 5
#define WIFI_MANAGER_RETRY_DELAY_MS 1000
#define WIFI_MANAGER_KEEP_AP_AFTER_CONNECT 1
#define WIFI_MANAGER_AP_MAX_CONNECTIONS 4

/* Параметри сховища Wi-Fi. Використовуються всередині wifi_manager.c. */
#define WIFI_MANAGER_NVS_NAMESPACE "storage"
#define WIFI_MANAGER_NVS_SSID_KEY "wifi_ssid"
#define WIFI_MANAGER_NVS_PASS_KEY "wifi_pass"
#define WIFI_MANAGER_MAX_SSID_LEN 32
#define WIFI_MANAGER_MAX_PASS_LEN 64

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    WIFI_MANAGER_EVENT_STA_CONNECTED = 0,
    WIFI_MANAGER_EVENT_STA_DISCONNECTED,
    WIFI_MANAGER_EVENT_AP_STARTED,
    WIFI_MANAGER_EVENT_AP_STOPPED
} wifi_manager_event_t;

typedef void (*wifi_manager_event_cb_t)(wifi_manager_event_t event, void *context);

typedef struct {
    const char *ap_ssid;
    const char *ap_password;
    uint8_t max_sta_retries;
    uint32_t retry_delay_ms;
    bool keep_ap_after_connect;
    uint8_t ap_max_connections;
} wifi_manager_config_t;

typedef struct {
    bool sta_connected;
    bool ap_active;
    bool ip_valid;
    bool rssi_valid;
    char ssid[33];
    char ip[16];
    int8_t rssi;
} wifi_manager_status_t;

esp_err_t wifi_manager_init(const wifi_manager_config_t *config,
                            wifi_manager_event_cb_t event_callback,
                            void *event_context);
esp_err_t wifi_manager_register_http_handlers(httpd_handle_t server);
bool wifi_manager_is_connected(void);
bool wifi_manager_is_ap_active(void);
esp_err_t wifi_manager_get_status(wifi_manager_status_t *status);
esp_err_t wifi_manager_get_sta_ip_info(esp_netif_ip_info_t *ip_info);
esp_err_t wifi_manager_get_ap_ip_info(esp_netif_ip_info_t *ip_info);

#ifdef __cplusplus
}
#endif

#endif /* WIFI_MANAGER_H */
