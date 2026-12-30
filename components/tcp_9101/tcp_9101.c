#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "tcp_9101.h"

#define GRBL_UART_NUM      UART_NUM_1
#define GRBL_TX_PIN        13
#define GRBL_RX_PIN        14
// #define GRBL_BAUD_RATE     115200
#define UART_BUF_SIZE      1024
#define TCP_PORT_9101      9101

static const char *TAG = "GRBL_BRIDGE";

// Стани арбітра
typedef enum {
    UART_OWNER_NONE = 0,
    UART_OWNER_TCP_9101,
    UART_OWNER_HPGL_9100, // Зарезервовано на майбутнє
    UART_OWNER_WEB_UI     // Зарезервовано на майбутнє
} uart_owner_t;

static volatile uart_owner_t s_uart_owner = UART_OWNER_NONE;
static SemaphoreHandle_t s_arbiter_mutex = NULL;
static volatile int s_client_sock_9101 = -1;
static volatile bool uart_driver_installed = false;

// Спроба захопити UART1 конкретним джерелом
bool uart_arbiter_acquire(uart_owner_t requester) {
    bool granted = false;
    xSemaphoreTake(s_arbiter_mutex, portMAX_DELAY);
    if (s_uart_owner == UART_OWNER_NONE || s_uart_owner == requester) {
        s_uart_owner = requester;
        granted = true;
    }
    xSemaphoreGive(s_arbiter_mutex);
    return granted;
}

// Звільнення UART1
void uart_arbiter_release(uart_owner_t owner) {
    xSemaphoreTake(s_arbiter_mutex, portMAX_DELAY);
    if (s_uart_owner == owner) {
        s_uart_owner = UART_OWNER_NONE;
    }
    xSemaphoreGive(s_arbiter_mutex);
}

// 3. Задача TCP-сервера на порту 9101 (TCP -> UART1)
void tcp_9101_server_task(void *arg) {
    struct sockaddr_in server_addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_port = htons(TCP_PORT_9101),
    };

    int listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    int opt = 1;
    setsockopt(listen_sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    bind(listen_sock, (struct sockaddr *)&server_addr, sizeof(server_addr));
    listen(listen_sock, 1);

    uint8_t *tcp_buf = malloc(UART_BUF_SIZE);
    ESP_LOGI(TAG, "TCP міст GRBL запущено на порту %d", TCP_PORT_9101);

    while (1) {
        struct sockaddr_in client_addr;
        socklen_t addr_len = sizeof(client_addr);
        int sock = accept(listen_sock, (struct sockaddr *)&client_addr, &addr_len);
        if (sock < 0) continue;

        // Вимикаємо алгоритм Нагла (TCP_NODELAY), щоб команди ? та ручні кроки йшли без затримок
        int nodelay = 1;
        setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

        ESP_LOGI(TAG, "Клієнт підключився до 9101");
        s_client_sock_9101 = sock;

        while (1) {
            int len = recv(sock, tcp_buf, UART_BUF_SIZE, 0);
            if (len <= 0) break; // Клієнт відключився

            // Запитуємо в арбітра право на передачу в UART1
            if (uart_arbiter_acquire(UART_OWNER_TCP_9101)) {
                uart_write_bytes(GRBL_UART_NUM, (const char *)tcp_buf, len);
            } else {
                const char *busy_msg = "error:BUSY (UART locked by another task)\r\n";
                send(sock, busy_msg, strlen(busy_msg), 0);
            }
        }

        ESP_LOGI(TAG, "Клієнт 9101 відключився");
        s_client_sock_9101 = -1;
        close(sock);
        uart_arbiter_release(UART_OWNER_TCP_9101);
    }
}
