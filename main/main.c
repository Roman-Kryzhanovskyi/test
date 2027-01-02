/* ========================================================================== */
/* CONFIGURATION                                                             */
/* Усі параметри, які зазвичай змінює користувач, згруповані за модулями.     */
/* ========================================================================== */

// --- LittleFS ---
#define LITTLEFS_BASE_PATH                    "/littlefs"
#define LITTLEFS_PARTITION_LABEL              "storage"
#define LITTLEFS_FORMAT_IF_MOUNT_FAILED       1
#define LITTLEFS_GROW_ON_MOUNT                0

// --- HTTP SERVER ---
#define HTTP_ENABLE                           1     // 1 - увімкнено, 0 - вимкнено
#define HTTP_SERVER_PORT                      80
#define HTTP_SERVER_MAX_URI_HANDLERS          48
#define HTTP_SERVER_LRU_PURGE                 1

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
#include "esp_littlefs.h"

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp32/spiram.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "nvs_flash.h"

#include "printer.h"
#include "tcp_9100.h"
#include "tcp_9101.h"
#include "wifi_manager.h"
#include "grbl.h"
#include "grbl_web.h"
#include "console_web.h"
#include "macros_web.h"

#include "uart1.h"

static const char *TAG = "HPGL_PLOTTER";

static bool s_services_started;
static bool s_grbl_initialized;
static httpd_handle_t s_http_server;
static QueueHandle_t s_network_lifecycle_queue;

typedef enum {
    NETWORK_LIFECYCLE_RECONCILE
} network_lifecycle_action_t;

/*void uart_test_task(void *arg)
{
    static const uint8_t command[] = "$I\r\n";

    while (1) {
        uart1_write(command, sizeof(command) - 1);
        vTaskDelay(pdMS_TO_TICKS(200));
    }
}*/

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

/* ========================================================================== */
/* LittleFS / HTTP                                                            */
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

static esp_err_t send_littlefs_file(httpd_req_t *req, const char *filepath)
{
    struct stat st;
    if (stat(filepath, &st) != 0) {
        ESP_LOGW(TAG, "Файл не знайдено у LittleFS: %s", filepath);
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
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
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
        snprintf(filepath, sizeof(filepath), "%s/index.html", LITTLEFS_BASE_PATH);
    } else {
        snprintf(filepath, sizeof(filepath), "%s%s", LITTLEFS_BASE_PATH, uri_clean);
    }

    return send_littlefs_file(req, filepath);
}

static esp_err_t init_littlefs(void)
{
    const esp_vfs_littlefs_conf_t config = {
        .base_path = LITTLEFS_BASE_PATH,
        .partition_label = LITTLEFS_PARTITION_LABEL,
        .format_if_mount_failed = (LITTLEFS_FORMAT_IF_MOUNT_FAILED != 0),
        .grow_on_mount = (LITTLEFS_GROW_ON_MOUNT != 0),
    };

    esp_err_t err = esp_vfs_littlefs_register(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Помилка монтування LittleFS (%s)", esp_err_to_name(err));
        return err;
    }

    size_t total = 0;
    size_t used = 0;
    if (esp_littlefs_info(LITTLEFS_PARTITION_LABEL, &total, &used) == ESP_OK) {
        ESP_LOGI(TAG, "LittleFS змонтовано: використано %u з %u байт",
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
    config.stack_size = 8192;
    config.server_port = HTTP_SERVER_PORT;
    config.max_uri_handlers = HTTP_SERVER_MAX_URI_HANDLERS;
    config.lru_purge_enable = (HTTP_SERVER_LRU_PURGE != 0);

    esp_err_t err = httpd_start(&s_http_server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Не вдалося запустити HTTP-сервер: %s", esp_err_to_name(err));
        return err;
    }

    const httpd_uri_t web_routes[] = {
        { .uri = "/favicon.ico", .method = HTTP_GET, .handler = favicon_get_handler },
        { .uri = "/", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/index.html", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/network.html", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/pens.html", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/grbl.html", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/macros.html", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/console.html", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/css/style.css", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/js/app.js", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/js/console.js", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/js/macros.js", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/images/icon.ico", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/js/index.js", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/js/network.js", .method = HTTP_GET, .handler = static_file_get_handler },
    };

    for (size_t i = 0; i < sizeof(web_routes) / sizeof(web_routes[0]); ++i) {
        err = httpd_register_uri_handler(s_http_server, &web_routes[i]);
        if (err != ESP_OK) break;
    }

    if (err == ESP_OK) err = wifi_manager_register_http_handlers(s_http_server);
    if (err == ESP_OK) err = grbl_web_register_http_handlers(s_http_server);
    if (err == ESP_OK) err = console_web_register_http_handlers(s_http_server);
    if (err == ESP_OK) err = macros_web_register_http_handlers(s_http_server);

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

void print_memory_stats(void);

static void stop_network_services(void);

static esp_err_t start_network_services(void)
{
    if (s_services_started) return ESP_OK;
    if (!wifi_manager_is_connected() && !wifi_manager_is_ap_active())
        return ESP_ERR_INVALID_STATE;

    esp_err_t err;

    /* GRBL is hardware-dependent, but its startup is deliberately gated
       behind a usable STA connection or a started AP. */
    if (!s_grbl_initialized) {
        err = grbl_init();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "GRBL initialization failed: %s", esp_err_to_name(err));
            return err;
        }
        s_grbl_initialized = true;
    }

    /* Each start function returns only after its listener is bound/listening. */
    err = tcp_9100_start(&s_printer_tcp_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "TCP 9100 start: %s", esp_err_to_name(err));
        goto rollback;
    }

    err = tcp_9101_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "TCP 9101 start: %s", esp_err_to_name(err));
        goto rollback;
    }

    if (!s_http_server) {
        err = start_webserver();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "HTTP server start: %s", esp_err_to_name(err));
            goto rollback;
        }
    }

    if (!s_http_server) {
        err = ESP_ERR_INVALID_STATE;
        ESP_LOGE(TAG, "HTTP server is required by the printer discovery service");
        goto rollback;
    }

    err = printer_start(s_http_server);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Printer discovery start: %s", esp_err_to_name(err));
        goto rollback;
    }

    s_services_started = true;
    ESP_LOGI(TAG, "All network services started in sequence");
    print_memory_stats();
    return ESP_OK;

rollback:
    stop_network_services();
    return err;
}

static void stop_network_services(void)
{
    /* Reverse startup order. Stop discovery before its HTTP endpoints. */
    printer_stop();

    if (s_http_server) {
        httpd_stop(s_http_server);
        s_http_server = NULL;
    }

    tcp_9101_stop();
    tcp_9100_stop();

    for (int attempt = 0; attempt < 50; ++attempt) {
        if (tcp_9101_is_stopped() && tcp_9100_is_stopped()) break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    if (s_services_started) {
        ESP_LOGI(TAG, "Network services stopped");
    }
    s_services_started = false;
}

static void app_wifi_event_callback(wifi_manager_event_t event, void *context)
{
    (void)event;
    (void)context;

    /* Keep only the latest state-change notification; the task checks the
       actual STA/AP state, so stale START/STOP events cannot undo newer state. */
    if (s_network_lifecycle_queue) {
        network_lifecycle_action_t action = NETWORK_LIFECYCLE_RECONCILE;
        (void)xQueueOverwrite(s_network_lifecycle_queue, &action);
    }
}

static void network_lifecycle_task(void *argument)
{
    (void)argument;
    network_lifecycle_action_t action;

    while (xQueueReceive(s_network_lifecycle_queue, &action, portMAX_DELAY) == pdTRUE) {
        (void)action;
        vTaskDelay(pdMS_TO_TICKS(100));

        const bool network_ready =
            wifi_manager_is_connected() || wifi_manager_is_ap_active();

        if (network_ready) {
            if (!s_services_started) {
                esp_err_t err = start_network_services();
                if (err != ESP_OK) {
                    ESP_LOGE(TAG, "Service startup will be retried: %s",
                             esp_err_to_name(err));
                    vTaskDelay(pdMS_TO_TICKS(1000));
                    if (s_network_lifecycle_queue) {
                        network_lifecycle_action_t retry = NETWORK_LIFECYCLE_RECONCILE;
                        (void)xQueueOverwrite(s_network_lifecycle_queue, &retry);
                    }
                }
            }
        } else if (s_services_started || s_http_server ||
                   !tcp_9100_is_stopped() || !tcp_9101_is_stopped()) {
            stop_network_services();
        }
    }
}

void print_memory_stats(void) {
    static const char *TAG = "MEM_CHECK";
    // Перевірка ініціалізації зовнішньої PSRAM (синтаксис ESP-IDF v4.4)
    if (!esp_spiram_is_initialized()) {
        ESP_LOGE(TAG, "PSRAM НЕ ініціалізована!");
    } else {
        ESP_LOGI(TAG, "PSRAM розмір (фізично): %u байт", (unsigned int)esp_spiram_get_size());
    }

    // Вільна внутрішня швидка SRAM
    size_t free_internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t largest_internal = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);

    // Вільна зовнішня PSRAM
    size_t free_spiram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    size_t largest_spiram = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    ESP_LOGI(TAG, "=== СТАН ПАМ'ЯТІ ===");
    ESP_LOGI(TAG, "Внутрішня SRAM: вільно %u КБ (макс. суцільний блок: %u КБ)",
             (unsigned int)(free_internal / 1024),
             (unsigned int)(largest_internal / 1024));
    ESP_LOGI(TAG, "Зовнішня PSRAM: вільно %u КБ (макс. суцільний блок: %u КБ)",
             (unsigned int)(free_spiram / 1024),
             (unsigned int)(largest_spiram / 1024));
}

/* ========================================================================== */
/* APP ENTRY                                                                  */
/* ========================================================================== */

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES ||
        err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    /* Core networking prerequisites. No network service starts before Wi-Fi. */
    ESP_ERROR_CHECK(init_littlefs());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    s_network_lifecycle_queue = xQueueCreate(1, sizeof(network_lifecycle_action_t));
    ESP_ERROR_CHECK(s_network_lifecycle_queue ? ESP_OK : ESP_ERR_NO_MEM);

    ESP_ERROR_CHECK(xTaskCreate(network_lifecycle_task,
                                "network_lifecycle",
                                4096,
                                NULL,
                                4,
                                NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);

    /* Wi-Fi starts last among the prerequisites. The lifecycle task waits for
       STA_GOT_IP or WIFI_EVENT_AP_START before initializing GRBL and services. */
    ESP_ERROR_CHECK(wifi_manager_init(&s_wifi_config,
                                      app_wifi_event_callback,
                                      NULL));

    ESP_LOGI(TAG, "Core and filesystem ready; waiting for STA IP or AP start");
}
