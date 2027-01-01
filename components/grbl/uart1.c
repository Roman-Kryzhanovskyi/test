/* uart1.c - UART1 driver for ESP32 */

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "uart1.h"


/* ---------------------------------------------------------
 * Private variables
 * --------------------------------------------------------- */

static const char *TAG = "UART_1";
static QueueHandle_t s_event_queue = NULL;
static TaskHandle_t s_event_task = NULL;
static bool s_initialized = false;
static uart1_rx_callback_t s_rx_callback = NULL;
static void *s_rx_context = NULL;
static portMUX_TYPE s_callback_mux = portMUX_INITIALIZER_UNLOCKED;

/* ---------------------------------------------------------
 * Notify owner
 * --------------------------------------------------------- */

static void uart1_notify_owner(
    uart1_rx_event_t event,
    size_t length)
{
    uart1_rx_callback_t callback;
    void *context;

    portENTER_CRITICAL(&s_callback_mux);

    callback = s_rx_callback;
    context = s_rx_context;

    portEXIT_CRITICAL(&s_callback_mux);

    if (callback != NULL) {
        callback(event, length, context);
    }
}

/* ---------------------------------------------------------
 * UART event task
 * --------------------------------------------------------- */
static void uart1_event_task(void *arg)
{
    uart_event_t event;

    while (1) {

        if (xQueueReceive(
                s_event_queue,
                &event,
                portMAX_DELAY) != pdTRUE) {
            continue;
        }

        switch (event.type) {

            case UART_DATA:
            case UART_PATTERN_DET:
                /* Drain data on both threshold and idle-timeout events. */
                uart1_notify_owner(
                    UART1_RX_EVENT_LINE,
                    (size_t)event.size
                );
                break;

            case UART_BUFFER_FULL:
                ESP_LOGE(TAG, "UART RX buffer full");
                uart_flush_input(UART1_PORT);
                xQueueReset(s_event_queue);
                uart1_notify_owner(
                    UART1_RX_EVENT_BUFFER_FULL,
                    (size_t)event.size
                );
                break;

            case UART_FIFO_OVF:
                ESP_LOGE(TAG, "UART RX FIFO overflow; flushing RX");
                uart_flush_input(UART1_PORT);
                xQueueReset(s_event_queue);
                uart1_notify_owner(
                    UART1_RX_EVENT_FIFO_OVERFLOW,
                    (size_t)event.size
                );
                break;

            case UART_FRAME_ERR:
                ESP_LOGE(TAG, "UART frame error");
                break;

            case UART_PARITY_ERR:
                ESP_LOGE(TAG, "UART parity error");
                break;

            default:
                break;
        }
    }
}

/* ---------------------------------------------------------
 * Initialization
 * --------------------------------------------------------- */
esp_err_t uart1_init(uint32_t baudrate)
{
    if (s_initialized) {
        ESP_LOGE(TAG, "Порт UART1 вже ініціалізовано");
        return ESP_ERR_INVALID_STATE;
    }

    if (baudrate == 0) {
        ESP_LOGE(TAG, "Неприпустима швидкість UART1: %lu", (unsigned long)baudrate);
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err;

    uart_config_t config = {
        .baud_rate = baudrate,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_APB
    };

    /* Install UART driver */
    err = uart_driver_install(UART1_PORT,UART1_RX_BUFFER_SIZE,UART1_TX_BUFFER_SIZE,UART1_EVENT_QUEUE_SIZE,&s_event_queue,0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart_init driver_install failed: %s", esp_err_to_name(err));
        return err;
    }

    /* UART configuration */
    err = uart_param_config(UART1_PORT,&config);
    if (err != ESP_OK) goto error;

    /* GPIO configuration */
    err = uart_set_pin(UART1_PORT,UART1_TX_PIN,UART1_RX_PIN,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE);
    if (err != ESP_OK) goto error;

    /*
     * RX FIFO threshold.
     * UART_DATA is generated when this threshold
     * is reached.
     */
    err = uart_set_rx_full_threshold(UART1_PORT,UART1_RX_FULL_THRESHOLD);
    if (err != ESP_OK) goto error;

    /*
     * RX idle timeout.
     * Allows short data packets to generate UART_DATA
     * without waiting for FIFO threshold.
     *
     * This is only a driver notification mechanism,
     * not a line or protocol timeout.
     */
    err = uart_set_rx_timeout(UART1_PORT,UART1_RX_TIMEOUT);
    if (err != ESP_OK) goto error;

    /* Create UART event task */
    if (xTaskCreate(
            uart1_event_task,
            "uart1_event",
            UART1_TASK_STACK_SIZE,
            NULL,
            UART1_TASK_PRIORITY,
            &s_event_task
        ) != pdPASS) {

        err = ESP_ERR_NO_MEM;
        goto error;
    }
    s_initialized = true;
    ESP_LOGI( TAG, "UART1 initialized: baudrate=%lu, TX=%d, RX=%d", (unsigned long)baudrate, UART1_TX_PIN, UART1_RX_PIN);
    return ESP_OK;

error:
    ESP_LOGE(TAG,"UART1 initialization failed: %s",esp_err_to_name(err));
    uart_driver_delete(UART1_PORT);
    s_event_queue = NULL;
    s_event_task = NULL;
    return err;
}

/* ---------------------------------------------------------
 * Baudrate
 * --------------------------------------------------------- */

esp_err_t uart1_set_speed(uint32_t baudrate)
{
    esp_err_t err;
    if (!s_initialized) {
        ESP_LOGE(TAG, "Порт не ініціалізовано");
        return ESP_ERR_INVALID_STATE;
    }

    if (baudrate == 0) {
        ESP_LOGE(TAG, "Неприпустима швидкість UART1: %lu", (unsigned long)baudrate);
        return ESP_ERR_INVALID_ARG;
    }

    err = uart_set_baudrate(UART1_PORT,baudrate);

    if (err == ESP_OK) {
        ESP_LOGI(TAG,"Змінено швидкість: %lu біт/сек",(unsigned long)baudrate);
    }

    return err;
}

/* ---------------------------------------------------------
 * TX
 * --------------------------------------------------------- */

esp_err_t uart1_write(const uint8_t *data,size_t length)
{
    if (!s_initialized) {
        ESP_LOGE(TAG, "Порт не ініціалізовано");
        return ESP_ERR_INVALID_STATE;
    }

    if (data == NULL || length == 0) {
        ESP_LOGE(TAG, "Неприпустимі аргументи для запису в UART1");
        return ESP_ERR_INVALID_ARG;
    }

    int written = uart_write_bytes(UART1_PORT,(const char *)data,length);

    if (written < 0 || (size_t)written != length) {
        ESP_LOGE(TAG, "Помилка запису в UART1");
        return ESP_FAIL;
    }

    return ESP_OK;
}

/* ---------------------------------------------------------
 * RX
 * --------------------------------------------------------- */

int uart1_read(uint8_t *buffer, size_t length)
{
    if (!s_initialized) {
        ESP_LOGE(TAG, "Порт не ініціалізовано");
        return -1;
    }

    if (buffer == NULL || length == 0) {
        ESP_LOGE(TAG, "Неприпустимі аргументи для читання з UART1");
        return -1;
    }

    return uart_read_bytes(UART1_PORT,buffer,length,0);
}

/* ---------------------------------------------------------
 * RX callback registration
 * --------------------------------------------------------- */

esp_err_t uart1_set_rx_callback(uart1_rx_callback_t callback,void *context)
{
    if (!s_initialized) {
        ESP_LOGE(TAG, "Порт не ініціалізовано");
        return ESP_ERR_INVALID_STATE;
    }

    portENTER_CRITICAL(&s_callback_mux);

    s_rx_callback = callback;
    s_rx_context = context;

    portEXIT_CRITICAL(&s_callback_mux);

    return ESP_OK;
}

/* ---------------------------------------------------------
 * Driver state
 * --------------------------------------------------------- */

bool uart1_is_initialized(void)
{
    return s_initialized;
}
