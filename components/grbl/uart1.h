/* uart1.h - UART1 driver for ESP32 */

#ifndef UART1_H
#define UART1_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "driver/uart.h"
#include "esp_err.h"

/* ---------------------------------------------------------
 * Configuration
 * --------------------------------------------------------- */

#define UART1_PORT                 UART_NUM_1
#define UART1_TX_PIN               13
#define UART1_RX_PIN               14
#define UART1_BAUD_RATE_DEFAULT    115200
#define UART1_RX_BUFFER_SIZE       2048
#define UART1_TX_BUFFER_SIZE       0
#define UART1_EVENT_QUEUE_SIZE     20
#define UART1_RX_FULL_THRESHOLD    64
#define UART1_RX_TIMEOUT           2
#define UART1_TASK_STACK_SIZE      3072
#define UART1_TASK_PRIORITY        12

/* UART RX events */
typedef enum {
    UART1_RX_EVENT_LINE = 0,
    UART1_RX_EVENT_BUFFER_FULL,
    UART1_RX_EVENT_FIFO_OVERFLOW
} uart1_rx_event_t;

/* UART RX callback */
typedef void (*uart1_rx_callback_t)(
    uart1_rx_event_t event,
    size_t length,
    void *context
);

/* Initialization */
esp_err_t uart1_init(uint32_t baudrate);

/* Baudrate */
esp_err_t uart1_set_speed(uint32_t baudrate);

/* TX */
esp_err_t uart1_write(const uint8_t *data,size_t length);

/* RX */
int uart1_read(uint8_t *buffer, size_t length);

/* RX callback registration */
esp_err_t uart1_set_rx_callback(
    uart1_rx_callback_t callback,
    void *context
);

/* Driver state */
bool uart1_is_initialized(void);

#endif // UART1_H
