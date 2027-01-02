/* ========================================================================== */
/* CONFIGURATION                                                             */
/* Усі параметри, які зазвичай змінює користувач, згруповані за модулями.     */
/* ========================================================================== */

// --- LittleFS ---
#define LITTLEFS_BASE_PATH                    "/littlefs"
#define LITTLEFS_PARTITION_LABEL              "storage"
#define LITTLEFS_FORMAT_IF_MOUNT_FAILED       0
#define LITTLEFS_GROW_ON_MOUNT                0

/* ========================================================================== */
/* INCLUDES                                                                   */
/* ========================================================================== */

#include <stdbool.h>

#include "esp_event.h"
#include "web_server.h"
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


static const char *TAG = "HPGL_PLOTTER";

static bool s_services_started;
static bool s_grbl_initialized;
static httpd_handle_t s_http_server;
static QueueHandle_t s_network_lifecycle_queue;
static portMUX_TYPE s_network_lifecycle_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_network_restart_requested;

typedef enum {
    NETWORK_LIFECYCLE_RECONCILE
} network_lifecycle_action_t;



static const wifi_manager_config_t s_wifi_config = {
    .ap_ssid = WIFI_MANAGER_AP_SSID,
    .ap_password = WIFI_MANAGER_AP_PASSWORD,
    .max_sta_retries = WIFI_MANAGER_MAX_STA_RETRIES,
    .retry_delay_ms = WIFI_MANAGER_RETRY_DELAY_MS,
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

    /* Keep the configuration UI available even if an optional machine
       listener or printer-discovery service cannot start. */
    esp_err_t err = web_server_start(&s_http_server);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP server start: %s", esp_err_to_name(err));
        return err;
    }

    bool hpgl_enabled = false;
    bool grbl_enabled = false;

    if (wifi_manager_is_ap_active()) {
        ESP_LOGI(TAG, "AP/setup mode: printer TCP and discovery services are intentionally disabled");
    } else {
        if (s_grbl_initialized) {
            esp_err_t tcp_9100_err = tcp_9100_start(&s_printer_tcp_config);
            if (tcp_9100_err == ESP_OK) {
                hpgl_enabled = true;
            } else {
                ESP_LOGE(TAG, "TCP 9100 unavailable: %s", esp_err_to_name(tcp_9100_err));
            }

            esp_err_t tcp_9101_err = tcp_9101_start();
            if (tcp_9101_err == ESP_OK) {
                grbl_enabled = true;
            } else {
                ESP_LOGE(TAG, "TCP 9101 unavailable: %s", esp_err_to_name(tcp_9101_err));
            }
        } else {
            ESP_LOGE(TAG, "GRBL unavailable; machine TCP listeners are disabled");
        }

        /* Keep the HTTP hostname discoverable even if GRBL is unavailable. */
        err = printer_start(s_http_server, hpgl_enabled, grbl_enabled);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Discovery services unavailable: %s", esp_err_to_name(err));
        }
    }

    s_services_started = true;
    ESP_LOGI(TAG, "HTTP management interface started; optional services checked");
    print_memory_stats();
    return ESP_OK;
}
static void stop_network_services(void)
{
    /* Reverse startup order: discovery, machine listeners, then HTTP. */
    printer_stop();
    tcp_9101_stop();
    tcp_9100_stop();

    for (int attempt = 0; attempt < 50; ++attempt) {
        if (tcp_9101_is_stopped() && tcp_9100_is_stopped()) break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    if (s_http_server) {
        web_server_stop(&s_http_server);
    }

    if (s_services_started) {
        ESP_LOGI(TAG, "Network services stopped");
    }
    s_services_started = false;
}

static void app_wifi_event_callback(wifi_manager_event_t event, void *context)
{
    (void)context;

    /* A link loss may be followed by a quick reconnect before the lifecycle
       task runs. Preserve the disconnect so network-bound services are reset. */
    if ((event == WIFI_MANAGER_EVENT_STA_DISCONNECTED &&
         !wifi_manager_is_ap_active()) ||
        event == WIFI_MANAGER_EVENT_AP_STOPPED) {
        portENTER_CRITICAL(&s_network_lifecycle_mux);
        s_network_restart_requested = true;
        portEXIT_CRITICAL(&s_network_lifecycle_mux);
    }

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

        portENTER_CRITICAL(&s_network_lifecycle_mux);
        const bool restart_services = s_network_restart_requested;
        s_network_restart_requested = false;
        portEXIT_CRITICAL(&s_network_lifecycle_mux);

        if (restart_services && s_services_started) {
            stop_network_services();
        }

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
    if (err != ESP_OK) {
        ESP_LOGE(TAG,
                 "NVS initialization failed (%s). Automatic erase is disabled to protect saved Wi-Fi and GRBL settings; startup halted.",
                 esp_err_to_name(err));
        return;
    }

    /* Core runtime and event infrastructure. */
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    /* Persistent filesystem is mounted before any subsystem can use it. */
    ESP_ERROR_CHECK(init_littlefs());

    /* GRBL/UART initialization is independent of network availability. */
    err = grbl_init();
    if (err == ESP_OK) {
        s_grbl_initialized = true;
        ESP_LOGI(TAG, "GRBL Manager initialized before Wi-Fi startup");
    } else {
        ESP_LOGE(TAG, "GRBL initialization failed: %s; web recovery UI will remain available",
                 esp_err_to_name(err));
    }

    s_network_lifecycle_queue = xQueueCreate(1, sizeof(network_lifecycle_action_t));
    ESP_ERROR_CHECK(s_network_lifecycle_queue ? ESP_OK : ESP_ERR_NO_MEM);

    ESP_ERROR_CHECK(xTaskCreate(network_lifecycle_task,
                                "network_lifecycle",
                                4096,
                                NULL,
                                4,
                                NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);

    /* Wi-Fi is started only after storage, network core and GRBL are initialized. */
    ESP_ERROR_CHECK(wifi_manager_init(&s_wifi_config,
                                      app_wifi_event_callback,
                                      NULL));

    ESP_LOGI(TAG, "Core, filesystem and Wi-Fi manager initialized; waiting for STA IP or AP start");
}
