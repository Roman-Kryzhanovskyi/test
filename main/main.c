/* ========================================================================== */
/* CONFIGURATION                                                             */
/* Усі параметри, які зазвичай змінює користувач, згруповані за модулями.     */
/* ========================================================================== */

// --- SPIFFS --- 
#define SPIFFS_BASE_PATH                      "/spiffs"
#define SPIFFS_PARTITION_LABEL                "storage"
#define SPIFFS_MAX_FILES                      10
#define SPIFFS_FORMAT_IF_MOUNT_FAILED         1

// --- HTTP SERVER --- 
#define HTTP_ENABLE                           1     // 1 - увімкнено, 0 - вимкнено 
#define HTTP_SERVER_PORT                      80
#define HTTP_SERVER_MAX_URI_HANDLERS          16
#define HTTP_SERVER_LRU_PURGE                 1
/*
// --- WSD_PRINTER --- 
#define WSD_ENABLE                            1     // 1 - увімкнено, 0 - вимкнено 
#define WSD_CFG_DEVICE_UUID                   "cfe92100-67c4-11d4-a45f-64c6d22e0d87"
#define WSD_CFG_MANUFACTURER                  "SEIKO EPSON"
#define WSD_CFG_MANUFACTURER_URL              "http://www.epson.com"
#define WSD_CFG_MODEL_NAME                    "EPSON L3260 Series"
#define WSD_CFG_MODEL_NUMBER                  "L3260"
#define WSD_CFG_FIRMWARE_VERSION              "24.XE13Q2"
#define WSD_CFG_SERIAL_NUMBER                 "64C6D22E0D87"
#define WSD_CFG_FRIENDLY_NAME                 "EPSON L3260 Series"
#define WSD_CFG_PRESENTATION_URL              "http://%s:80/PRESENTATION/"
#define WSD_CFG_PRINTER_STATE                 "Idle"
#define WSD_CFG_PRINTER_STATE_REASON          "None"
#define WSD_CFG_QUEUED_JOB_COUNT              0U
#define WSD_CFG_ENABLE_WS_DISCOVERY           1
#define WSD_CFG_HTTP_PORT                     80
#define WSD_CFG_TASK_STACK_SIZE               8192
#define WSD_CFG_TASK_PRIORITY                 5
#define WSD_CFG_RX_BUFFER_SIZE                4096
#define WSD_CFG_TX_BUFFER_SIZE                8192

// --- UPNP_SERVICE / SSDP --- 
#define UPNP_ENABLE                           1     // 1 - увімкнено, 0 - вимкнено 
#define UPNP_PORT                             1900
#define UPNP_MCAST_IP                         "239.255.255.250"
#define UPNP_UUID                             "uuid:7475a000-0000-4000-8000-000000007476"
#define UPNP_DEVICE_TYPE                      "urn:schemas-upnp-org:device:Basic:1"
#define UPNP_FRIENDLY_NAME                    "HP 7475A Network Plotter"
#define UPNP_MANUFACTURER                     "Hewlett-Packard"
#define UPNP_MODEL_NAME                       "HP 7475A"
#define UPNP_SERIAL_NUMBER                    "7475A-ESP32"
#define UPNP_HTTP_PORT                        HTTP_SERVER_PORT
#define UPNP_DEVICE_XML_PATH                  "/upnp/device.xml"
#define UPNP_MAX_AGE_SECONDS                  1800
#define UPNP_RX_BUFFER_SIZE                   1024
#define UPNP_XML_BUFFER_SIZE                  2048
#define UPNP_TASK_STACK_SIZE                  4096
#define UPNP_TASK_PRIORITY                    4
*/
/* --- NET_SNIFFER --- */
#define NET_SNIFFER_LOG_UDP                   1
#define NET_SNIFFER_LOG_TCP                   1
#define NET_SNIFFER_UDP_IGNORE_PORT_1         53
#define NET_SNIFFER_UDP_IGNORE_PORT_2         5353
#define NET_SNIFFER_TCP_DETAIL_PORT           80

/* ========================================================================== */
/* INCLUDES                                                                   */
/* ========================================================================== */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_spiffs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

// #include "mdns_service.h"
#include "net_sniffer.h"
#include "printer_tcp.h"
#include "wifi_manager.h"
#include "wsd_printer.h"

static const char *TAG = "HPGL_PLOTTER";

static bool s_sta_ready;
// static bool s_webserver_ready;
static bool s_services_started;
static httpd_handle_t s_http_server;

static const wifi_manager_config_t s_wifi_config = {
    .ap_ssid = WIFI_MANAGER_AP_SSID,
    .ap_password = WIFI_MANAGER_AP_PASSWORD,
    .max_sta_retries = WIFI_MANAGER_MAX_STA_RETRIES,
    .retry_delay_ms = WIFI_MANAGER_RETRY_DELAY_MS,
    .keep_ap_after_connect = (WIFI_MANAGER_KEEP_AP_AFTER_CONNECT != 0),
    .ap_max_connections = WIFI_MANAGER_AP_MAX_CONNECTIONS,
};

static const printer_tcp_config_t s_printer_tcp_config = {
    .port = PRINT_PORT,
    .task_stack_size = PRINTER_TCP_TASK_STACK_SIZE,
    .task_priority = PRINTER_TCP_TASK_PRIORITY,
    .rx_buffer_size = PRINTER_TCP_RX_BUFFER_SIZE,
};

static const net_sniffer_config_t s_sniffer_config = {
    .log_udp = (NET_SNIFFER_LOG_UDP != 0),
    .log_tcp = (NET_SNIFFER_LOG_TCP != 0),
    .udp_ignore_port_1 = NET_SNIFFER_UDP_IGNORE_PORT_1,
    .udp_ignore_port_2 = NET_SNIFFER_UDP_IGNORE_PORT_2,
    .tcp_detail_port = NET_SNIFFER_TCP_DETAIL_PORT,
};

/* ========================================================================== */
/* SPIFFS / HTTP                                                              */
/* ========================================================================== */

static const char *guess_mime_type(const char *path)
{
    const char *ext = strrchr(path, '.');
    if (!ext) return "application/octet-stream";
    if (strcmp(ext, ".html") == 0 || strcmp(ext, ".htm") == 0) return "text/html; charset=utf-8";
    if (strcmp(ext, ".css") == 0) return "text/css; charset=utf-8";
    if (strcmp(ext, ".js") == 0) return "application/javascript; charset=utf-8";
    if (strcmp(ext, ".json") == 0) return "application/json; charset=utf-8";
    if (strcmp(ext, ".svg") == 0) return "image/svg+xml";
    if (strcmp(ext, ".png") == 0) return "image/png";
    if (strcmp(ext, ".jpg") == 0 || strcmp(ext, ".jpeg") == 0) return "image/jpeg";
    return "application/octet-stream";
}

static esp_err_t send_spiffs_file(httpd_req_t *req, const char *filepath)
{
    struct stat st;
    if (stat(filepath, &st) != 0) {
        ESP_LOGW(TAG, "Файл не знайдено у SPIFFS: %s", filepath);
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "File not found");
        return ESP_FAIL;
    }

    FILE *file = fopen(filepath, "rb");
    if (!file) {
        ESP_LOGE(TAG, "Не вдалося відкрити файл: %s", filepath);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to open file");
        return ESP_FAIL;
    }

    httpd_resp_set_type(req, guess_mime_type(filepath));
    char chunk[512];
    size_t read_bytes;
    esp_err_t err = ESP_OK;

    while ((read_bytes = fread(chunk, 1, sizeof(chunk), file)) > 0) {
        if (httpd_resp_send_chunk(req, chunk, read_bytes) != ESP_OK) {
            err = ESP_FAIL;
            break;
        }
    }

    fclose(file);
    if (err == ESP_OK) err = httpd_resp_send_chunk(req, NULL, 0);
    return err;
}

static esp_err_t favicon_get_handler(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t static_file_get_handler(httpd_req_t *req)
{
    char uri_clean[128] = {0};
    const char *query = strchr(req->uri, '?');
    const size_t uri_len = query ? (size_t)(query - req->uri) : strlen(req->uri);

    if (uri_len >= sizeof(uri_clean)) {
        httpd_resp_send_err(req, HTTPD_414_URI_TOO_LONG, "URI too long");
        return ESP_FAIL;
    }

    memcpy(uri_clean, req->uri, uri_len);
    uri_clean[uri_len] = '\0';

    if (strstr(uri_clean, "..") != NULL) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid path");
        return ESP_FAIL;
    }

    char filepath[192] = {0};
    if (strcmp(uri_clean, "/") == 0) {
        snprintf(filepath, sizeof(filepath), "%s/index.html", SPIFFS_BASE_PATH);
    } else {
        snprintf(filepath, sizeof(filepath), "%s%s", SPIFFS_BASE_PATH, uri_clean);
    }

    return send_spiffs_file(req, filepath);
}

static esp_err_t init_spiffs(void)
{
    const esp_vfs_spiffs_conf_t config = {
        .base_path = SPIFFS_BASE_PATH,
        .partition_label = SPIFFS_PARTITION_LABEL,
        .max_files = SPIFFS_MAX_FILES,
        .format_if_mount_failed = (SPIFFS_FORMAT_IF_MOUNT_FAILED != 0),
    };

    esp_err_t err = esp_vfs_spiffs_register(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Помилка монтування SPIFFS (%s)", esp_err_to_name(err));
        return err;
    }

    size_t total = 0;
    size_t used = 0;
    if (esp_spiffs_info(SPIFFS_PARTITION_LABEL, &total, &used) == ESP_OK) {
        ESP_LOGI(TAG, "SPIFFS змонтовано: використано %u з %u байт",
                 (unsigned)used, (unsigned)total);
    }
    return ESP_OK;
}

static esp_err_t start_webserver(void)
{
#if !HTTP_ENABLE
    ESP_LOGE(TAG, "HTTP-сервер вимкнено конфігурацією");
    return ESP_OK;
#else
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = HTTP_SERVER_PORT;
    config.max_uri_handlers = HTTP_SERVER_MAX_URI_HANDLERS;
    config.lru_purge_enable = (HTTP_SERVER_LRU_PURGE != 0);

    esp_err_t err = httpd_start(&s_http_server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Не вдалося запустити HTTP-сервер: %s", esp_err_to_name(err));
        return err;
    }
    // s_webserver_ready = true;
    ESP_LOGI(TAG, "HTTP-сервер запущено на порту %u", (unsigned)HTTP_SERVER_PORT);

    const httpd_uri_t favicon_uri = {
        .uri = "/favicon.ico", .method = HTTP_GET, .handler = favicon_get_handler,
    };
    const httpd_uri_t root_uri = {
        .uri = "/", .method = HTTP_GET, .handler = static_file_get_handler,
    };
    const httpd_uri_t pens_uri = {
        .uri = "/pens.html", .method = HTTP_GET, .handler = static_file_get_handler,
    };

    err = httpd_register_uri_handler(s_http_server, &favicon_uri);
    #if UPNP_ENABLE
    if (err == ESP_OK) err = wsd_printer_upnp_register_http_handlers(s_http_server);
    #endif
    if (err == ESP_OK) err = httpd_register_uri_handler(s_http_server, &root_uri);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_http_server, &pens_uri);
    if (err == ESP_OK) err = wifi_manager_register_http_handlers(s_http_server);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Не вдалося зареєструвати HTTP handlers: %s", esp_err_to_name(err));
        httpd_stop(s_http_server);
        s_http_server = NULL;
        return err;
    }

    return ESP_OK;
#endif
}

/* ========================================================================== */
/* NETWORK SERVICES                                                          */
/* ========================================================================== */

static void start_network_services_if_ready(void)
{
    if (!s_sta_ready || s_services_started) return;
    s_services_started = true;
    esp_err_t err = ESP_OK;
    err = start_webserver();
    if (err != ESP_OK) ESP_LOGE(TAG, "WEB server start: %s", esp_err_to_name(err));
    err = printer_tcp_start(&s_printer_tcp_config);
    if (err != ESP_OK) ESP_LOGE(TAG, "TCP print start: %s", esp_err_to_name(err));
    err = wsd_printer_start();
    if (err != ESP_OK) ESP_LOGE(TAG, "Помилка запуску WSD принтера: %s", esp_err_to_name(err));

}

static void app_wifi_event_callback(wifi_manager_event_t event, void *context)
{
    (void)context;

    if (event == WIFI_MANAGER_EVENT_STA_CONNECTED) {
        s_sta_ready = true;
        const esp_err_t sniff_err = net_sniffer_start(&s_sniffer_config);
        if (sniff_err != ESP_OK && sniff_err != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "Сніфер не запущено: %s", esp_err_to_name(sniff_err));
        }
        start_network_services_if_ready();
    } else if (event == WIFI_MANAGER_EVENT_STA_DISCONNECTED) {
        s_sta_ready = false;
        s_services_started = false;
        (void)net_sniffer_stop();
        ESP_LOGI(TAG, "Wi-Fi STA втратила з'єднання; менеджер виконує перепідключення");
    }
}

/* ========================================================================== */
/* APP ENTRY                                                                  */
/* ========================================================================== */

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    ESP_ERROR_CHECK(init_spiffs());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(wifi_manager_init(&s_wifi_config, app_wifi_event_callback, NULL));
    // ESP_ERROR_CHECK(start_webserver());
    // s_webserver_ready = true;

    if (wifi_manager_is_connected()) {
        s_sta_ready = true;
        const esp_err_t sniff_err = net_sniffer_start(&s_sniffer_config);
        if (sniff_err != ESP_OK && sniff_err != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "Сніфер не запущено: %s", esp_err_to_name(sniff_err));
        }
        start_network_services_if_ready();
    }
}