
/* grbl.h - GRBL Manager for ESP32 */

#ifndef GRBL_H
#define GRBL_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "esp_err.h"
#include "upper_gcode.h"

/* ---------------------------------------------------------
 * Configuration
 * --------------------------------------------------------- */

#define GRBL_DEFAULT_BAUDRATE       115200
#define GRBL_SETTINGS_COUNT         34

/* ---------------------------------------------------------
 * Owner
 * --------------------------------------------------------- */

typedef enum {
    GRBL_OWNER_NONE = 0,
    GRBL_OWNER_WEB_SETTINGS,
    GRBL_OWNER_WEB_CONSOLE,
    GRBL_OWNER_WEB_MACROS,
    GRBL_OWNER_TCP_9100,
    GRBL_OWNER_TCP_9101,
    GRBL_OWNER_COUNT
} grbl_owner_t;

/* ---------------------------------------------------------
 * Status
 * --------------------------------------------------------- */

typedef enum {
    GRBL_STATUS_UNINITIALIZED = 0,
    GRBL_STATUS_IDLE,
    GRBL_STATUS_BUSY,
    GRBL_STATUS_ERROR
} grbl_status_t;

/* ----------------------------------------------------------
 * PARAMETERS
 * --------------------------------------------------------- */

typedef struct {
    uint16_t id;
    float default_value;
    float current_value;
    bool current_valid;
    float bank_value[2];
    bool bank_valid[2];
} grbl_setting_t;

/* ---------------------------------------------------------
 * RX callback
 * --------------------------------------------------------- */

/**
 * @brief Callback for complete GRBL response lines.
 *
 * @param line     Null-terminated response line.
 * @param context  User context.
 */
typedef void (*grbl_rx_callback_t)(
    const char *line,
    void *context
);

/* ---------------------------------------------------------
 * Initialization
 * --------------------------------------------------------- */

/**
 * @brief Initialize GRBL Manager and UART.
 */
esp_err_t grbl_init(void);

/* ---------------------------------------------------------
 * Access control
 * --------------------------------------------------------- */

/**
 * @brief Acquire exclusive access to GRBL.
 *
 * @param owner       Requesting owner.
 * @param timeout_ms Maximum wait time in milliseconds.
 */
esp_err_t grbl_open(
    grbl_owner_t owner,
    uint32_t timeout_ms
);

/**
 * @brief Acquire GRBL access and set UART speed atomically.
 *
 * This function is intended for the WEB owner.
 */
esp_err_t grbl_open_with_speed(
    grbl_owner_t owner,
    uint32_t baudrate,
    uint32_t timeout_ms
);

/**
 * @brief Release exclusive access to GRBL.
 *
 * @param owner Current owner.
 */
esp_err_t grbl_close(grbl_owner_t owner);

/**
 * @brief Get current owner.
 */
grbl_owner_t grbl_get_owner(void);

/* ---------------------------------------------------------
 * G-code communication
 * --------------------------------------------------------- */

/**
 * @brief Send G-code command.
 *
 * Ordinary commands are processed sequentially.
 * Realtime commands are forwarded immediately.
 *
 * @param owner Owner sending the command.
 * @param data  Null-terminated command.
 */
esp_err_t grbl_send(
    grbl_owner_t owner,
    const char *data
);

/* Prepare one upper-level RS274 block into GRBL-ready command lines. */
esp_err_t grbl_prepare_upper(const char *line, upper_gcode_result_t *result);

/* ---------------------------------------------------------
 * Callback
 * --------------------------------------------------------- */

/**
 * @brief Register RX callback for an owner.
 *
 * Pass NULL to unregister the callback.
 *
 * @param owner     Owner.
 * @param callback  Response callback.
 * @param context   User context.
 */
esp_err_t grbl_set_callback(
    grbl_owner_t owner,
    grbl_rx_callback_t callback,
    void *context
);

/* ---------------------------------------------------------
 * UART speed
 * --------------------------------------------------------- */

/* Change UART speed only while the caller owns GRBL Manager. */
esp_err_t grbl_set_speed_for_owner(grbl_owner_t owner, uint32_t baudrate);

/* Legacy API: changes speed only while the manager is free. */
esp_err_t grbl_set_speed(uint32_t baudrate);

uint32_t grbl_get_speed(void);

/* ---------------------------------------------------------
 * Controller response settings
 * --------------------------------------------------------- */

esp_err_t grbl_set_discard_responses(bool enabled);
bool grbl_get_discard_responses(void);

/*----------------------------------------------------------
 * PARAMETERS
 * --------------------------------------------------------- */

/**
 * @brief Set a parameter value.
 *
 * @param key    Parameter key.
 * @param value  Parameter value.
 */
esp_err_t grbl_set_param(const char *key, uint32_t value);

/**
 * @brief Get a parameter value.
 *
 * @param key          Parameter key.
 * @param default_value Default value.
 *
 * @return Parameter value or default value if not found.
 */
uint32_t grbl_get_param(const char *key, uint32_t default_value);

/**
 * @brief Get a GRBL setting value.
 *
 * @param id    Setting ID.
 * @param value Pointer to store the setting value.
 *
 * @return ESP_OK if successful, ESP_FAIL otherwise.
 */
float grbl_get_setting(uint16_t id);

/* Enumerate compile-time machine defaults. */
esp_err_t grbl_get_setting_default_by_index(size_t index, uint16_t *id, float *value);

/**
 * @brief Set a GRBL setting value.
 *
 * @param id    Setting ID.
 * @param value Setting value.
 *
 * @return ESP_OK if successful, ESP_FAIL otherwise.
 */
esp_err_t grbl_set_setting(uint16_t id, float value);

/* Two persistent archive columns: bank must be 1 or 2. */
esp_err_t grbl_get_setting_bank(uint8_t bank, uint16_t id, float *value);
esp_err_t grbl_set_setting_bank(uint8_t bank, uint16_t id, float value);

/* ---------------------------------------------------------
 * Status
 * --------------------------------------------------------- */

/**
 * @brief Get GRBL Manager status.
 */
grbl_status_t grbl_get_status(void);

/* Physical controller status from the response to $I. */
bool grbl_is_connected(void);
const char *grbl_get_firmware_version(void);

esp_err_t grbl_send_data(grbl_owner_t owner,const uint8_t *data,size_t length);

#endif /* GRBL_H */
