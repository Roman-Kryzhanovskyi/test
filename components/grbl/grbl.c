
/* grbl.c - GRBL Manager for ESP32 */

#include "grbl.h"
#include "uart1.h"
#include "gcode_macros.h"
#include "upper_gcode.h"

#include <string.h>
#include <stddef.h>
#include <stdint.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "esp_log.h"

/* ---------------------------------------------------------
 * Configuration
 * --------------------------------------------------------- */

#define GRBL_RX_LINE_SIZE    256
#define GRBL_DEFAULT_0       0.0f
#define GRBL_DEFAULT_1       0.0f
#define GRBL_DEFAULT_2       0.0f
#define GRBL_DEFAULT_3       0.0f
#define GRBL_DEFAULT_4       0.0f
#define GRBL_DEFAULT_5       0.0f
#define GRBL_DEFAULT_6       0.0f

#define GRBL_DEFAULT_10      0.0f
#define GRBL_DEFAULT_11      0.0f
#define GRBL_DEFAULT_12      0.0f
#define GRBL_DEFAULT_13      0.0f

#define GRBL_DEFAULT_20      0.0f
#define GRBL_DEFAULT_21      0.0f
#define GRBL_DEFAULT_22      0.0f
#define GRBL_DEFAULT_23      0.0f
#define GRBL_DEFAULT_24      0.0f
#define GRBL_DEFAULT_25      0.0f
#define GRBL_DEFAULT_26      0.0f
#define GRBL_DEFAULT_27      0.0f

#define GRBL_DEFAULT_30      0.0f
#define GRBL_DEFAULT_31      0.0f
#define GRBL_DEFAULT_32      0.0f

#define GRBL_DEFAULT_100     0.0f
#define GRBL_DEFAULT_101     0.0f
#define GRBL_DEFAULT_102     0.0f

#define GRBL_DEFAULT_110     0.0f
#define GRBL_DEFAULT_111     0.0f
#define GRBL_DEFAULT_112     0.0f

#define GRBL_DEFAULT_120     0.0f
#define GRBL_DEFAULT_121     0.0f
#define GRBL_DEFAULT_122     0.0f

#define GRBL_DEFAULT_130     0.0f
#define GRBL_DEFAULT_131     0.0f
#define GRBL_DEFAULT_132     0.0f

/* ---------------------------------------------------------
 * Private variables
 * --------------------------------------------------------- */

static const char *TAG = "GRBL";

static SemaphoreHandle_t s_access_mutex = NULL;

static grbl_owner_t s_owner = GRBL_OWNER_NONE;
static grbl_status_t s_status = GRBL_STATUS_UNINITIALIZED;
static uint32_t s_baudrate = GRBL_DEFAULT_BAUDRATE;
static bool s_discard_responses = false;
static volatile bool s_controller_connected = false;
static char s_firmware_version[GRBL_RX_LINE_SIZE] = {0};

/*  machine settings */
static grbl_setting_t s_settings[GRBL_SETTINGS_COUNT] = {
    { 0,   GRBL_DEFAULT_0, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 1,   GRBL_DEFAULT_1, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 2,   GRBL_DEFAULT_2, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 3,   GRBL_DEFAULT_3, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 4,   GRBL_DEFAULT_4, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 5,   GRBL_DEFAULT_5, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 6,   GRBL_DEFAULT_6, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 10,  GRBL_DEFAULT_10, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 11,  GRBL_DEFAULT_11, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 12,  GRBL_DEFAULT_12, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 13,  GRBL_DEFAULT_13, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 20,  GRBL_DEFAULT_20, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 21,  GRBL_DEFAULT_21, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 22,  GRBL_DEFAULT_22, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 23,  GRBL_DEFAULT_23, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 24,  GRBL_DEFAULT_24, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 25,  GRBL_DEFAULT_25, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 26,  GRBL_DEFAULT_26, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 27,  GRBL_DEFAULT_27, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 30,  GRBL_DEFAULT_30, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 31,  GRBL_DEFAULT_31, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 32,  GRBL_DEFAULT_32, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 100,  GRBL_DEFAULT_100, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 101,  GRBL_DEFAULT_101, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 102,  GRBL_DEFAULT_102, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 110,  GRBL_DEFAULT_110, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 111,  GRBL_DEFAULT_111, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 112,  GRBL_DEFAULT_112, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 120,  GRBL_DEFAULT_120, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 121,  GRBL_DEFAULT_121, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 122,  GRBL_DEFAULT_122, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 130,  GRBL_DEFAULT_130, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 131,  GRBL_DEFAULT_131, 0.0f, false, { 0.0f, 0.0f }, { false, false } },
    { 132,  GRBL_DEFAULT_132, 0.0f, false, { 0.0f, 0.0f }, { false, false } }
};

/* RX callbacks for each owner */
typedef struct {
    grbl_rx_callback_t callback;
    void *context;
} grbl_callback_entry_t;

static grbl_callback_entry_t s_callbacks[GRBL_OWNER_COUNT];

/* RX line buffer */
static char s_rx_line[GRBL_RX_LINE_SIZE];
static size_t s_rx_line_length = 0;

/* ---------------------------------------------------------
 * Private functions
 * --------------------------------------------------------- */

 static grbl_setting_t *grbl_find_setting(uint16_t id)
{
    for (size_t i = 0; i < GRBL_SETTINGS_COUNT; i++) {
        if (s_settings[i].id == id) {
            return &s_settings[i];
        }
    }

    return NULL;
}

 static esp_err_t grbl_nvs_save_u32(const char *key,uint32_t value)
 {
    if (key == NULL || key[0] == '\0' || strlen(key) > 15) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err;

    err = nvs_open("grbl", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS open failed: %s", esp_err_to_name(err));
        return err;
    }

    err = nvs_set_u32(handle, key, value);

    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }

    nvs_close(handle);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS save failed: %s", esp_err_to_name(err));
    }

    return err;
}

static uint32_t grbl_nvs_load_u32(const char *key,uint32_t default_value)
{
    nvs_handle_t handle;
    uint32_t value = default_value;

    esp_err_t err = nvs_open("grbl", NVS_READONLY, &handle);

    if (err != ESP_OK) {
        return default_value;
    }

    err = nvs_get_u32(handle, key, &value);

    nvs_close(handle);

    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return default_value;
    }

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS read failed: %s", esp_err_to_name(err));
        return default_value;
    }

    return value;
}

static void grbl_rx_process_byte(uint8_t byte)
{
    if (byte == '\r') {
        return;
    }

    if (byte == '\n') {
        s_rx_line[s_rx_line_length] = '\0';

        if (s_rx_line_length > 0) {
            if (strncmp(s_rx_line, "[VER:", 5) == 0) {
                strncpy(s_firmware_version, s_rx_line, sizeof(s_firmware_version) - 1);
                s_firmware_version[sizeof(s_firmware_version) - 1] = '\0';
                s_controller_connected = true;
                ESP_LOGI(TAG, "GRBL controller detected: %s", s_firmware_version);
            }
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

static void grbl_uart_rx_callback(uart1_rx_event_t event,size_t length,void *context)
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
    esp_err_t err;

    if (s_status != GRBL_STATUS_UNINITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }

    memset(s_callbacks, 0, sizeof(s_callbacks));
    s_access_mutex = xSemaphoreCreateMutex();

    if (s_access_mutex == NULL) {
        ESP_LOGE(TAG, "Failed to create access mutex");
        return ESP_ERR_NO_MEM;
    }

    err = gcode_macros_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "G-code macro storage initialization failed: %s", esp_err_to_name(err));
        vSemaphoreDelete(s_access_mutex);
        s_access_mutex = NULL;
        return err;
    }

    s_baudrate = grbl_nvs_load_u32("baudrate", GRBL_DEFAULT_BAUDRATE);
    err = uart1_init(s_baudrate);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "UART initialization failed: %s",esp_err_to_name(err));
        vSemaphoreDelete(s_access_mutex);
        s_access_mutex = NULL;
        return err;
    }

    s_discard_responses = grbl_nvs_load_u32("discard_resp", 0) != 0;

    err = uart1_set_rx_callback(grbl_uart_rx_callback, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register UART RX callback");

        vSemaphoreDelete(s_access_mutex);
        s_access_mutex = NULL;

        return err;
    }

    s_owner = GRBL_OWNER_NONE;
    s_rx_line_length = 0;
    s_controller_connected = false;
    s_firmware_version[0] = '\0';
    s_status = GRBL_STATUS_IDLE;

    /* Read firmware identification once; cache it for the dashboard. */
    err = uart1_write((const uint8_t *)"$I\n", 3);
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(500));
        if (!s_controller_connected) {
            ESP_LOGW(TAG, "GRBL controller did not answer startup $I probe");
        }
    } else {
        ESP_LOGW(TAG, "Could not send startup $I probe: %s", esp_err_to_name(err));
    }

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

    if (owner <= GRBL_OWNER_NONE || owner >= GRBL_OWNER_COUNT) {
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

esp_err_t grbl_open_with_speed(
    grbl_owner_t owner,
    uint32_t baudrate,
    uint32_t timeout_ms
)
{
    if (s_status == GRBL_STATUS_UNINITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }

    if (owner <= GRBL_OWNER_NONE || owner >= GRBL_OWNER_COUNT || baudrate == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    TickType_t timeout = (timeout_ms == UINT32_MAX)
        ? portMAX_DELAY
        : pdMS_TO_TICKS(timeout_ms);

    if (xSemaphoreTake(s_access_mutex, timeout) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    uint32_t old_baudrate = s_baudrate;

    esp_err_t err = uart1_set_speed(baudrate);

    if (err != ESP_OK) {
        xSemaphoreGive(s_access_mutex);
        return err;
    }

    err = grbl_nvs_save_u32("baudrate", baudrate);

    if (err != ESP_OK) {
        esp_err_t restore_err = uart1_set_speed(old_baudrate);

        if (restore_err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to restore UART speed");
            s_status = GRBL_STATUS_ERROR;
        }

        xSemaphoreGive(s_access_mutex);
        return err;
    }

    s_baudrate = baudrate;
    s_owner = owner;
    s_status = GRBL_STATUS_BUSY;
    s_rx_line_length = 0;

    ESP_LOGI(
        TAG,
        "Access acquired by owner %d, baudrate: %lu",
        owner,
        (unsigned long)baudrate
    );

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

esp_err_t grbl_prepare_upper(const char *line, upper_gcode_result_t *result)
{
    if (s_status == GRBL_STATUS_UNINITIALIZED) return ESP_ERR_INVALID_STATE;
    return upper_gcode_prepare(line, result);
}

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

    if (owner <= GRBL_OWNER_NONE || owner >= GRBL_OWNER_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }

    s_callbacks[owner].callback = callback;
    s_callbacks[owner].context = context;

    return ESP_OK;
}

/* ---------------------------------------------------------
 * NVS parameters
 * --------------------------------------------------------- */

esp_err_t grbl_set_param(const char *key, uint32_t value)
{
    if (s_status == GRBL_STATUS_UNINITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }

    if (s_owner != GRBL_OWNER_NONE) {
        return ESP_ERR_INVALID_STATE;
    }

    return grbl_nvs_save_u32(key, value);
}

uint32_t grbl_get_param(const char *key, uint32_t default_value)
{
    return grbl_nvs_load_u32(key, default_value);
}

/* ---------------------------------------------------------
 * UART speed
 * --------------------------------------------------------- */

esp_err_t grbl_set_speed_for_owner(grbl_owner_t owner, uint32_t baudrate)
{
    if (s_status == GRBL_STATUS_UNINITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }

    if (owner <= GRBL_OWNER_NONE || owner >= GRBL_OWNER_COUNT ||
        s_owner != owner) {
        return ESP_ERR_INVALID_STATE;
    }

    if (baudrate < 9600 || baudrate > 250000) {
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t old_baudrate = s_baudrate;
    esp_err_t err = uart1_set_speed(baudrate);

    if (err != ESP_OK) {
        return err;
    }

    err = grbl_nvs_save_u32("baudrate", baudrate);
    if (err != ESP_OK) {
        esp_err_t restore_err = uart1_set_speed(old_baudrate);
        if (restore_err != ESP_OK) {
            s_status = GRBL_STATUS_ERROR;
            ESP_LOGE(TAG, "Failed to restore UART speed after NVS error");
        }
        return err;
    }

    s_baudrate = baudrate;
    ESP_LOGI(TAG, "UART speed set by owner %d to %lu",
             owner, (unsigned long)baudrate);
    return ESP_OK;
}

esp_err_t grbl_set_speed(uint32_t baudrate)
{
    if (s_status == GRBL_STATUS_UNINITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }

    if (s_owner != GRBL_OWNER_NONE) {
        return ESP_ERR_INVALID_STATE;
    }

    if (baudrate < 9600 || baudrate > 250000) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = uart1_set_speed(baudrate);
    if (err != ESP_OK) {
        return err;
    }

    err = grbl_nvs_save_u32("baudrate", baudrate);
    if (err != ESP_OK) {
        return err;
    }

    s_baudrate = baudrate;
    return ESP_OK;
}

uint32_t grbl_get_speed(void)
{
    return s_baudrate;
}

esp_err_t grbl_set_discard_responses(bool enabled)
{
    if (s_status == GRBL_STATUS_UNINITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = grbl_nvs_save_u32(
        "discard_resp",
        enabled ? 1 : 0
    );

    if (err != ESP_OK) {
        return err;
    }

    s_discard_responses = enabled;

    ESP_LOGI(TAG, "Discard controller responses: %s",
             enabled ? "enabled" : "disabled");

    return ESP_OK;
}

bool grbl_get_discard_responses(void)
{
    return s_discard_responses;
}

/* ---------------------------------------------------------
 * Status
 * --------------------------------------------------------- */

grbl_status_t grbl_get_status(void)
{
    return s_status;
}

bool grbl_is_connected(void)
{
    return s_controller_connected;
}

const char *grbl_get_firmware_version(void)
{
    return s_firmware_version;
}

/* ---------------------------------------------------------
 * Settings
 * --------------------------------------------------------- */

esp_err_t grbl_get_setting_default_by_index(size_t index, uint16_t *id, float *value)
{
    if (index >= GRBL_SETTINGS_COUNT || id == NULL || value == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *id = s_settings[index].id;
    *value = s_settings[index].default_value;
    return ESP_OK;
}

float grbl_get_setting(uint16_t id)
{
    grbl_setting_t *setting = grbl_find_setting(id);

    if (setting == NULL) {
        return NAN;
    }

    return setting->current_valid
         ? setting->current_value
         : setting->default_value;
}

esp_err_t grbl_set_setting(uint16_t id, float value)
{
    grbl_setting_t *setting = grbl_find_setting(id);

    if (setting == NULL) {
        return ESP_ERR_NOT_FOUND;
    }

    setting->current_value = value;
    setting->current_valid = true;

    return ESP_OK;
}

esp_err_t grbl_get_setting_bank(uint8_t bank, uint16_t id, float *value)
{
    grbl_setting_t *setting;

    if ((bank != 1 && bank != 2) || value == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    setting = grbl_find_setting(id);
    if (setting == NULL) {
        return ESP_ERR_NOT_FOUND;
    }

    if (!setting->bank_valid[bank - 1]) {
        return ESP_ERR_NVS_NOT_FOUND;
    }

    *value = setting->bank_value[bank - 1];
    return ESP_OK;
}

esp_err_t grbl_set_setting_bank(uint8_t bank, uint16_t id, float value)
{
    grbl_setting_t *setting;

    if ((bank != 1 && bank != 2) || !isfinite(value)) {
        return ESP_ERR_INVALID_ARG;
    }

    setting = grbl_find_setting(id);
    if (setting == NULL) {
        return ESP_ERR_NOT_FOUND;
    }

    setting->bank_value[bank - 1] = value;
    setting->bank_valid[bank - 1] = true;
    return ESP_OK;
}

esp_err_t grbl_send_data(grbl_owner_t owner,const uint8_t *data,size_t length)
{
    if (s_status == GRBL_STATUS_UNINITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }

    if (data == NULL || length == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (s_owner != owner || owner == GRBL_OWNER_NONE) {
        return ESP_ERR_INVALID_STATE;
    }

    return uart1_write(data, length);
}
