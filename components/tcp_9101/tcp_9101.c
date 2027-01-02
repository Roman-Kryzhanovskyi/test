/* TCP 9101: transparent GRBL bridge or line/ACK sender. */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>

#include <sys/time.h>
#include <unistd.h>
#include <lwip/sockets.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "tcp_9101.h"
#include "grbl.h"

#define TCP_9101_PORT          9101
#define TCP_9101_BUFFER_SIZE   512
#define TCP_9101_LINE_SIZE     256
#define TCP_9101_QUEUE_DEPTH   16
#define TCP_9101_TASK_STACK    4096
#define TCP_9101_TASK_PRIORITY 5

static const char *TAG = "TCP_9101";
static volatile bool s_started;
static volatile bool s_stop_requested;
static volatile int s_listener_socket = -1;
static volatile int s_client_socket = -1;
static SemaphoreHandle_t s_start_sem;
static SemaphoreHandle_t s_stop_sem;
static esp_err_t s_start_result = ESP_FAIL;

typedef struct {
    char line[TCP_9101_LINE_SIZE];
} grbl_line_t;

typedef struct {
    QueueHandle_t queue;
    volatile bool overflow;
} callback_context_t;

static bool is_realtime_byte(uint8_t byte)
{
    return byte == 0x18 || byte == '?' || byte == '!' || byte == '~' ||
           byte == 0x84 || byte == 0x85 ||
           (byte >= 0x90 && byte <= 0x97) ||
           (byte >= 0x99 && byte <= 0x9E) ||
           byte == 0xA0 || byte == 0xA1;
}

static void grbl_response_callback(const char *line, void *context)
{
    callback_context_t *ctx = (callback_context_t *)context;
    if (!ctx || !ctx->queue || !line) return;

    grbl_line_t item;
    strlcpy(item.line, line, sizeof(item.line));
    /* Never block the UART RX callback on a slow TCP client. */
    if (xQueueSend(ctx->queue, &item, 0) != pdTRUE) {
        ctx->overflow = true;
    }
}

static bool socket_send_all(int sock, const void *data, size_t length)
{
    const uint8_t *p = (const uint8_t *)data;
    while (length > 0) {
        int sent = send(sock, p, length, 0);
        if (sent <= 0) return false;
        p += sent;
        length -= (size_t)sent;
    }
    return true;
}

static bool queue_or_send_command(QueueHandle_t commands,
                                  bool *command_in_flight,
                                  const char *text)
{
    grbl_line_t item = {0};
    int n = snprintf(item.line, sizeof(item.line), "%s\n", text);
    if (n <= 0 || n >= sizeof(item.line)) return false;

    if (!*command_in_flight && uxQueueMessagesWaiting(commands) == 0) {
        if (grbl_send_data(GRBL_OWNER_TCP_9101,
                           (const uint8_t *)item.line, (size_t)n) != ESP_OK)
            return false;
        *command_in_flight = true;
        return true;
    }
    return xQueueSend(commands, &item, 0) == pdTRUE;
}

static bool prepare_and_queue_line(QueueHandle_t commands,
                                   bool *command_in_flight,
                                   const char *line)
{
    if (line[0] == '$') {
        return queue_or_send_command(commands, command_in_flight, line);
    }

    upper_gcode_result_t prepared;
    if (grbl_prepare_upper(line, &prepared) != ESP_OK) {
        ESP_LOGW(TAG, "Invalid or unsupported upper G-code block: %s", line);
        return false;
    }
    for (size_t i = 0; i < prepared.count; ++i) {
        if (!queue_or_send_command(commands, command_in_flight,
                                   prepared.commands[i]))
            return false;
    }
    return true;
}

static void close_client(int sock, QueueHandle_t response_queue,
                         grbl_owner_t owner, bool acquired)
{
    if (acquired) {
        (void)grbl_set_callback(owner, NULL, NULL);
        (void)grbl_close(owner);
    }
    if (response_queue) vQueueDelete(response_queue);
    shutdown(sock, SHUT_RDWR);
    close(sock);
}

static void serve_client(int sock)
{
    int nodelay = 1;
    (void)setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

    if (grbl_open(GRBL_OWNER_TCP_9101, 0) != ESP_OK) {
        ESP_LOGW(TAG, "TCP client rejected: GRBL is busy");
        close(sock);
        return;
    }

    QueueHandle_t responses = xQueueCreate(TCP_9101_QUEUE_DEPTH, sizeof(grbl_line_t));
    if (!responses) {
        ESP_LOGE(TAG, "Cannot create response queue");
        (void)grbl_close(GRBL_OWNER_TCP_9101);
        close(sock);
        return;
    }

    callback_context_t callback_context = { .queue = responses, .overflow = false };
    if (grbl_set_callback(GRBL_OWNER_TCP_9101,
                          grbl_response_callback, &callback_context) != ESP_OK) {
        vQueueDelete(responses);
        (void)grbl_close(GRBL_OWNER_TCP_9101);
        close(sock);
        return;
    }

    /* The existing NVS-backed option selects the acknowledged line mode. */
    const bool acknowledged_mode = grbl_get_discard_responses();
    uint8_t rx[TCP_9101_BUFFER_SIZE];
    char line[TCP_9101_LINE_SIZE];
    size_t line_length = 0;
    bool command_in_flight = false;
    bool failed = false;
    QueueHandle_t commands = acknowledged_mode
        ? xQueueCreate(TCP_9101_QUEUE_DEPTH, sizeof(grbl_line_t)) : NULL;

    if (acknowledged_mode && !commands) {
        close_client(sock, responses, GRBL_OWNER_TCP_9101, true);
        return;
    }

    ESP_LOGI(TAG, "Client connected; mode=%s",
             acknowledged_mode ? "line/ACK" : "transparent");

    while (!failed && !s_stop_requested) {
        fd_set read_set;
        FD_ZERO(&read_set);
        FD_SET(sock, &read_set);
        struct timeval tv = { .tv_sec = 0, .tv_usec = 20000 };
        int ready = select(sock + 1, &read_set, NULL, NULL, &tv);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (ready > 0 && FD_ISSET(sock, &read_set)) {
            int count = recv(sock, rx, sizeof(rx), 0);
            if (count <= 0) break;

            if (!acknowledged_mode) {
                if (grbl_send_data(GRBL_OWNER_TCP_9101, rx, (size_t)count) != ESP_OK) {
                    failed = true;
                }
            } else {
                for (int i = 0; i < count && !failed; ++i) {
                    uint8_t ch = rx[i];

                    /* GRBL realtime bytes bypass line buffering and ACK flow control. */
                    if (is_realtime_byte(ch)) {
                        if (grbl_send_data(GRBL_OWNER_TCP_9101, &ch, 1) != ESP_OK) {
                            failed = true;
                        } else if (ch == 0x18) {
                            /*
                             * Soft reset discards the controller's pending
                             * parser work. Drop stale ACK state and queued lines.
                             */
                            command_in_flight = false;
                            line_length = 0;
                            xQueueReset(commands);
                            xQueueReset(responses);
                        }
                        continue;
                    }

                    if (ch == '\r') continue;
                    if (ch == '\n') {
                        if (line_length > 0) {
                            line[line_length] = '\0';
                            /*
                             * Prepare macro expansion before queueing. Each
                             * generated line waits for its own GRBL "ok".
                             */
                            if (!prepare_and_queue_line(commands,
                                                        &command_in_flight,
                                                        line)) {
                                ESP_LOGE(TAG, "Command preparation/queue failed");
                                failed = true;
                            }
                        }
                        line_length = 0;
                    } else if (line_length < TCP_9101_LINE_SIZE - 2) {
                        line[line_length++] = (char)ch;
                    } else {
                        ESP_LOGE(TAG, "TCP command line too long");
                        failed = true;
                    }
                }
            }
        }

        if (callback_context.overflow) {
            ESP_LOGE(TAG, "GRBL response queue overflow");
            failed = true;
        }

        grbl_line_t response;
        while (!failed && xQueueReceive(responses, &response, 0) == pdTRUE) {
            if (!acknowledged_mode) {
                char out[TCP_9101_LINE_SIZE + 2];
                size_t n = strlen(response.line);
                memcpy(out, response.line, n);
                out[n++] = '\r';
                out[n++] = '\n';
                if (!socket_send_all(sock, out, n)) failed = true;
            } else if (strcmp(response.line, "ok") == 0) {
                command_in_flight = false;
            } else if (strncmp(response.line, "error", 5) == 0) {
                ESP_LOGW(TAG, "GRBL rejected command: %s", response.line);
                failed = true;
            }
        }

        if (acknowledged_mode && !failed && !command_in_flight) {
            grbl_line_t command;
            if (xQueueReceive(commands, &command, 0) == pdTRUE) {
                size_t n = strlen(command.line);
                if (grbl_send_data(GRBL_OWNER_TCP_9101,
                                   (const uint8_t *)command.line, n) != ESP_OK) {
                    failed = true;
                } else {
                    command_in_flight = true;
                }
            }
        }
    }

    if (commands) vQueueDelete(commands);
    close_client(sock, responses, GRBL_OWNER_TCP_9101, true);
    ESP_LOGI(TAG, "TCP client disconnected%s", failed ? " (transfer stopped)" : "");
}

static void tcp_9101_server_task(void *argument)
{
    (void)argument;
    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_port = htons(TCP_9101_PORT),
    };

    int listener = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (listener < 0) {
        ESP_LOGE(TAG, "socket failed: errno=%d", errno);
        s_start_result = ESP_FAIL;
        s_started = false;
        xSemaphoreGive(s_start_sem);
        xSemaphoreGive(s_stop_sem);
        vTaskDelete(NULL);
        return;
    }

    int reuse = 1;
    (void)setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    struct timeval accept_timeout = { .tv_sec = 1, .tv_usec = 0 };
    (void)setsockopt(listener, SOL_SOCKET, SO_RCVTIMEO,
                     &accept_timeout, sizeof(accept_timeout));
    if (bind(listener, (struct sockaddr *)&address, sizeof(address)) < 0 ||
        listen(listener, 1) < 0) {
        ESP_LOGE(TAG, "Cannot listen on port %d: errno=%d", TCP_9101_PORT, errno);
        close(listener);
        s_start_result = ESP_FAIL;
        s_started = false;
        xSemaphoreGive(s_start_sem);
        xSemaphoreGive(s_stop_sem);
        vTaskDelete(NULL);
        return;
    }

    s_listener_socket = listener;
    s_start_result = ESP_OK;
    xSemaphoreGive(s_start_sem);
    ESP_LOGI(TAG, "TCP server listening on port %d", TCP_9101_PORT);

    while (!s_stop_requested) {
        struct sockaddr_storage peer;
        socklen_t peer_len = sizeof(peer);
        int sock = accept(listener, (struct sockaddr *)&peer, &peer_len);
        if (sock < 0) {
            if (s_stop_requested) break;
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            ESP_LOGW(TAG, "accept failed: errno=%d", errno);
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        s_client_socket = sock;
        serve_client(sock);
        s_client_socket = -1;
    }

    shutdown(listener, SHUT_RDWR);
    close(listener);
    s_listener_socket = -1;
    s_started = false;
    s_stop_requested = false;
    ESP_LOGI(TAG, "TCP 9101 server stopped");
    xSemaphoreGive(s_stop_sem);
    vTaskDelete(NULL);
}

esp_err_t tcp_9101_start(void)
{
    if (s_started) return ESP_OK;

    if (!s_start_sem) s_start_sem = xSemaphoreCreateBinary();
    if (!s_stop_sem) s_stop_sem = xSemaphoreCreateBinary();
    if (!s_start_sem || !s_stop_sem) return ESP_ERR_NO_MEM;

    (void)xSemaphoreTake(s_start_sem, 0);
    (void)xSemaphoreTake(s_stop_sem, 0);
    s_stop_requested = false;
    s_started = true;
    s_start_result = ESP_FAIL;

    if (xTaskCreate(tcp_9101_server_task, "tcp_9101",
                    TCP_9101_TASK_STACK, NULL,
                    TCP_9101_TASK_PRIORITY, NULL) != pdPASS) {
        s_started = false;
        return ESP_ERR_NO_MEM;
    }

    if (xSemaphoreTake(s_start_sem, pdMS_TO_TICKS(3000)) != pdTRUE) {
        tcp_9101_stop();
        return ESP_ERR_TIMEOUT;
    }
    return s_start_result;
}

void tcp_9101_stop(void)
{
    if (!s_started) return;

    s_stop_requested = true;
    if (s_listener_socket >= 0) shutdown(s_listener_socket, SHUT_RDWR);
    if (s_client_socket >= 0) shutdown(s_client_socket, SHUT_RDWR);

    /* The server task signals only after its client and listener are closed. */
    if (s_stop_sem) {
        (void)xSemaphoreTake(s_stop_sem, pdMS_TO_TICKS(5000));
    }
}

bool tcp_9101_is_stopped(void)
{
    return !s_started;
}
