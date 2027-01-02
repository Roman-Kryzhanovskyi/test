#include "freertos/semphr.h"
#include "tcp_9100.h"

static const char *TAG = "PRINTER_TCP";
static uint16_t s_print_port;
static uint32_t s_task_stack_size;
static uint32_t s_task_priority;
static uint32_t s_rx_buffer_size;
static char *s_rx_buffer;
static volatile bool s_task_started;
static SemaphoreHandle_t s_start_sem;
static esp_err_t s_start_result = ESP_FAIL;
static TaskHandle_t s_task_handle;
static volatile int s_listen_socket = -1;
static volatile int s_client_socket = -1;
static volatile bool s_stop_requested;

static void signal_start_result(esp_err_t result)
{
    s_start_result = result;
    if (s_start_sem) xSemaphoreGive(s_start_sem);
}

static void tcp_print_server_task(void *argument)
{
    (void)argument;
    s_task_handle = xTaskGetCurrentTaskHandle();

    struct sockaddr_in dest_addr = {
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_family = AF_INET,
        .sin_port = htons(s_print_port),
    };

    int listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (listen_sock < 0) {
        ESP_LOGE(TAG, "Не вдалося створити сокет порту %u (errno=%d)",
                 (unsigned)s_print_port, errno);
        s_task_started = false;
        s_task_handle = NULL;
        signal_start_result(ESP_FAIL);
        free(s_rx_buffer);
        s_rx_buffer = NULL;
        vTaskDelete(NULL);
        return;
    }
    s_listen_socket = listen_sock;

    int reuse = 1;
    (void)setsockopt(listen_sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct timeval accept_timeout = {
        .tv_sec = 1,
        .tv_usec = 0,
    };
    (void)setsockopt(listen_sock, SOL_SOCKET, SO_RCVTIMEO,
                     &accept_timeout, sizeof(accept_timeout));

    if (bind(listen_sock, (struct sockaddr *)&dest_addr, sizeof(dest_addr)) < 0) {
        ESP_LOGE(TAG, "Помилка bind порту %u (errno=%d)",
                 (unsigned)s_print_port, errno);
        close(listen_sock);
        s_listen_socket = -1;
        s_task_started = false;
        s_task_handle = NULL;
        signal_start_result(ESP_FAIL);
        free(s_rx_buffer);
        s_rx_buffer = NULL;
        vTaskDelete(NULL);
        return;
    }

    if (listen(listen_sock, 1) < 0) {
        ESP_LOGE(TAG, "Помилка listen порту %u (errno=%d)",
                 (unsigned)s_print_port, errno);
        close(listen_sock);
        s_listen_socket = -1;
        s_task_started = false;
        s_task_handle = NULL;
        signal_start_result(ESP_FAIL);
        free(s_rx_buffer);
        s_rx_buffer = NULL;
        vTaskDelete(NULL);
        return;
    }

    signal_start_result(ESP_OK);
    ESP_LOGI(TAG, "Сервер TCP/%u запущено",
             (unsigned)s_print_port);

    for (;;) {
        if (s_stop_requested) {
            close(listen_sock);
            s_listen_socket = -1;
            s_task_started = false;
            s_task_handle = NULL;
            s_stop_requested = false;
            if (s_rx_buffer) {
                free(s_rx_buffer);
                s_rx_buffer = NULL;
            }
            ESP_LOGI(TAG, "TCP/%u: сервер зупинено", (unsigned)s_print_port);
            vTaskDelete(NULL);
            return;
        }

        struct sockaddr_storage source_addr;
        socklen_t addr_len = sizeof(source_addr);
        int sock = accept(listen_sock, (struct sockaddr *)&source_addr, &addr_len);
        if (sock < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            ESP_LOGW(TAG, "TCP/%u: accept помилка (errno=%d)",
                     (unsigned)s_print_port, errno);
            continue;
        }

        s_client_socket = sock;
        ESP_LOGI(TAG, "Прийнято вхідне з'єднання друку");
        struct timeval recv_timeout = {
            .tv_sec = 1,
            .tv_usec = 0,
        };
        (void)setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO,
                         &recv_timeout, sizeof(recv_timeout));
        int len;
        while ((len = recv(sock, s_rx_buffer, s_rx_buffer_size - 1U, 0)) > 0) {
            s_rx_buffer[len] = '\0';
            printf("%s", s_rx_buffer);
        }
        if (len < 0) {
            ESP_LOGW(TAG, "TCP/%u: recv помилка (errno=%d)",
                     (unsigned)s_print_port, errno);
        }
        printf("\n");
        ESP_LOGI(TAG, "Завдання друку завершено");
        close(sock);
        s_client_socket = -1;
    }
}

esp_err_t tcp_9100_start(const printer_tcp_config_t *config)
{
    if (s_task_started) return ESP_OK;
    if (s_stop_requested) return ESP_ERR_INVALID_STATE;

    s_print_port = PRINT_PORT;
    s_task_stack_size = PRINTER_TCP_TASK_STACK_SIZE;
    s_task_priority = PRINTER_TCP_TASK_PRIORITY;
    s_rx_buffer_size = PRINTER_TCP_RX_BUFFER_SIZE;

    if (config) {
        if (config->port) s_print_port = config->port;
        if (config->task_stack_size) s_task_stack_size = config->task_stack_size;
        if (config->task_priority) s_task_priority = config->task_priority;
        if (config->rx_buffer_size) s_rx_buffer_size = config->rx_buffer_size;
    }

    if (!s_print_port || s_rx_buffer_size < 2 || !s_task_stack_size) {
        return ESP_ERR_INVALID_ARG;
    }

    s_rx_buffer = malloc(s_rx_buffer_size);
    if (!s_rx_buffer) return ESP_ERR_NO_MEM;

    if (!s_start_sem) s_start_sem = xSemaphoreCreateBinary();
    if (!s_start_sem) {
        free(s_rx_buffer);
        s_rx_buffer = NULL;
        return ESP_ERR_NO_MEM;
    }
    (void)xSemaphoreTake(s_start_sem, 0);
    s_start_result = ESP_FAIL;
    s_stop_requested = false;
    s_task_started = true;
    const BaseType_t result = xTaskCreate(tcp_print_server_task,
                                          "tcp_print_server",
                                          s_task_stack_size, NULL,
                                          (UBaseType_t)s_task_priority, &s_task_handle);
    if (result != pdPASS) {
        s_task_started = false;
        free(s_rx_buffer);
        s_rx_buffer = NULL;
        ESP_LOGE(TAG, "Не вдалося створити задачу TCP/%u", (unsigned)s_print_port);
        return ESP_ERR_NO_MEM;
    }

    if (xSemaphoreTake(s_start_sem, pdMS_TO_TICKS(3000)) != pdTRUE) {
        tcp_9100_stop();
        return ESP_ERR_TIMEOUT;
    }
    return s_start_result;
}

void tcp_9100_stop(void)
{
    if (!s_task_started) {
        s_stop_requested = false;
        return;
    }

    s_stop_requested = true;
    if (s_listen_socket >= 0) shutdown(s_listen_socket, SHUT_RDWR);
    if (s_client_socket >= 0) shutdown(s_client_socket, SHUT_RDWR);
}

bool tcp_9100_is_stopped(void)
{
    return !s_task_started && !s_stop_requested;
}
