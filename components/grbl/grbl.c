
/* grbl.c - GRBL Manager for ESP32 */

#include "grbl.h"
#include "uart1.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "esp_log.h"

/* ---------------------------------------------------------
 * Configuration
 * --------------------------------------------------------- */

#define GRBL_RX_LINE_SIZE    256

/* ---------------------------------------------------------
 * Private variables
 * --------------------------------------------------------- */

static const char *TAG = "GRBL";

static SemaphoreHandle_t s_access_mutex = NULL;

static grbl_owner_t s_owner = GRBL_OWNER_NONE;
static grbl_status_t s_status = GRBL_STATUS_UNINITIALIZED;

static uint32_t s_baudrate = GRBL_DEFAULT_BAUDRATE;

/* RX callbacks for each owner */
typedef struct {
    grbl_rx_callback_t callback;
    void *context;
} grbl_callback_entry_t;

static grbl_callback_entry_t s_callbacks[4];

/* RX line buffer */
static char s_rx_line[GRBL_RX_LINE_SIZE];
static size_t s_rx_line_length = 0;

/* ---------------------------------------------------------
 * Private functions
 * --------------------------------------------------------- */

 static uint32_t grbl_load_baudrate(void)
{
    nvs_handle_t handle;
    uint32_t baudrate = GRBL_DEFAULT_BAUDRATE;

    if (nvs_open("grbl", NVS_READONLY, &handle) != ESP_OK) {
        return baudrate;
    }

    esp_err_t err = nvs_get_u32(handle, "baudrate", &baudrate);

    nvs_close(handle);

    if (err != ESP_OK || baudrate == 0) {
        baudrate = GRBL_DEFAULT_BAUDRATE;
    }

    return baudrate;
}

static void grbl_rx_process_byte(uint8_t byte)
{
    if (byte == '\r') {
        return;
    }

    if (byte == '\n') {
        s_rx_line[s_rx_line_length] = '\0';

        if (s_rx_line_length > 0) {
            grbl_owner_t owner = s_owner;

            if (owner > GRBL_OWNER_NONE && owner <= GRBL_OWNER_TCP_9101) {
                grbl_callback_entry_t *entry = &s_callbacks[owner];

                if (entry->callback != NULL) {
                    entry->callback(s_rx_line, entry->context);
                }
            }

            ESP_LOGD(TAG, "RX: %s", s_rx_line);
        }

        s_rx_line_length = 0;
        return;
    }

    if (s_rx_line_length < GRBL_RX_LINE_SIZE - 1) {
        s_rx_line[s_rx_line_length++] = (char)byte;
    } else {
        ESP_LOGE(TAG, "RX line buffer overflow");
        s_rx_line_length = 0;
    }
}

/* ---------------------------------------------------------
 * UART RX callback
 * --------------------------------------------------------- */

static void grbl_uart_rx_callback(
    uart1_rx_event_t event,
    size_t length,
    void *context
)
{
    uint8_t buffer[128];
    size_t remaining = length;

    (void)context;

    switch (event) {

    case UART1_RX_EVENT_LINE:

        while (remaining > 0) {
            size_t chunk = remaining;

            if (chunk > sizeof(buffer)) {
                chunk = sizeof(buffer);
            }

            int received = uart1_read(buffer, chunk);

            if (received <= 0) {
                break;
            }

            for (int i = 0; i < received; i++) {
                grbl_rx_process_byte(buffer[i]);
            }

            remaining -= (size_t)received;
        }

        break;

    case UART1_RX_EVENT_BUFFER_FULL:

        ESP_LOGE(TAG, "UART RX buffer full");

        s_rx_line_length = 0;

        if (s_owner != GRBL_OWNER_NONE) {
            grbl_callback_entry_t *entry = &s_callbacks[s_owner];

            if (entry->callback != NULL) {
                entry->callback("error:RX_BUFFER_FULL", entry->context);
            }
        }

        break;

    case UART1_RX_EVENT_FIFO_OVERFLOW:

        ESP_LOGE(TAG, "UART FIFO overflow");

        s_rx_line_length = 0;

        if (s_owner != GRBL_OWNER_NONE) {
            grbl_callback_entry_t *entry = &s_callbacks[s_owner];

            if (entry->callback != NULL) {
                entry->callback("error:RX_FIFO_OVERFLOW", entry->context);
            }
        }

        break;

    default:
        break;
    }
}

/* ---------------------------------------------------------
 * Initialization
 * --------------------------------------------------------- */

esp_err_t grbl_init(void)
{
    if (s_status != GRBL_STATUS_UNINITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }

    s_access_mutex = xSemaphoreCreateMutex();

    if (s_access_mutex == NULL) {
        ESP_LOGE(TAG, "Failed to create access mutex");
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = uart1_init(grbl_load_baudrate());

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "UART initialization failed: %s",
                 esp_err_to_name(err));
        vSemaphoreDelete(s_access_mutex);
        s_access_mutex = NULL;
        return err;
    }

    err = uart1_set_rx_callback(grbl_uart_rx_callback, NULL);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "UART callback registration failed");
        return err;
    }

    s_owner = GRBL_OWNER_NONE;
    s_baudrate = GRBL_DEFAULT_BAUDRATE;
    s_rx_line_length = 0;
    s_status = GRBL_STATUS_IDLE;

    ESP_LOGI(TAG, "GRBL Manager initialized");

    return ESP_OK;
}

/* ---------------------------------------------------------
 * Access control
 * --------------------------------------------------------- */

esp_err_t grbl_open(grbl_owner_t owner, uint32_t timeout_ms)
{
    if (s_status == GRBL_STATUS_UNINITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }

    if (owner <= GRBL_OWNER_NONE || owner > GRBL_OWNER_TCP_9101) {
        return ESP_ERR_INVALID_ARG;
    }

    TickType_t timeout = (timeout_ms == UINT32_MAX)
        ? portMAX_DELAY
        : pdMS_TO_TICKS(timeout_ms);

    if (xSemaphoreTake(s_access_mutex, timeout) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    s_owner = owner;
    s_status = GRBL_STATUS_BUSY;
    s_rx_line_length = 0;

    ESP_LOGI(TAG, "Access acquired by owner %d", owner);

    return ESP_OK;
}

esp_err_t grbl_close(grbl_owner_t owner)
{
    if (s_status == GRBL_STATUS_UNINITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }

    if (s_owner != owner || owner == GRBL_OWNER_NONE) {
        return ESP_ERR_INVALID_STATE;
    }

    s_owner = GRBL_OWNER_NONE;
    s_status = GRBL_STATUS_IDLE;
    s_rx_line_length = 0;

    xSemaphoreGive(s_access_mutex);

    ESP_LOGI(TAG, "Access released by owner %d", owner);

    return ESP_OK;
}

grbl_owner_t grbl_get_owner(void)
{
    return s_owner;
}

/* ---------------------------------------------------------
 * G-code communication
 * --------------------------------------------------------- */

esp_err_t grbl_send(grbl_owner_t owner, const char *data)
{
    if (s_status == GRBL_STATUS_UNINITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }

    if (data == NULL || data[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    if (s_owner != owner || owner == GRBL_OWNER_NONE) {
        return ESP_ERR_INVALID_STATE;
    }

    return uart1_write((const uint8_t *)data, strlen(data));
}

/* ---------------------------------------------------------
 * Callback registration
 * --------------------------------------------------------- */

esp_err_t grbl_set_callback(
    grbl_owner_t owner,
    grbl_rx_callback_t callback,
    void *context
)
{
    if (s_status == GRBL_STATUS_UNINITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }

    if (owner <= GRBL_OWNER_NONE || owner > GRBL_OWNER_TCP_9101) {
        return ESP_ERR_INVALID_ARG;
    }

    s_callbacks[owner].callback = callback;
    s_callbacks[owner].context = context;

    return ESP_OK;
}

/* ---------------------------------------------------------
 * UART speed
 * --------------------------------------------------------- */

esp_err_t grbl_set_speed(uint32_t baudrate)
{
    if (s_status == GRBL_STATUS_UNINITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }

    if (baudrate == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (s_owner != GRBL_OWNER_NONE) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = uart1_set_speed(baudrate);

    if (err == ESP_OK) {
        s_baudrate = baudrate;
        ESP_LOGI(TAG, "UART speed changed to %lu", (unsigned long)baudrate);
    }

    return err;
}

uint32_t grbl_get_speed(void)
{
    return s_baudrate;
}

/* ---------------------------------------------------------
 * Status
 * --------------------------------------------------------- */

grbl_status_t grbl_get_status(void)
{
    return s_status;
}
