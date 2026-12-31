
/* grbl.h - GRBL Manager for ESP32 */

#ifndef GRBL_H
#define GRBL_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "esp_err.h"

/* ---------------------------------------------------------
 * Configuration
 * --------------------------------------------------------- */

#define GRBL_DEFAULT_BAUDRATE       115200

/* ---------------------------------------------------------
 * Owner
 * --------------------------------------------------------- */

typedef enum {
    GRBL_OWNER_NONE = 0,
    GRBL_OWNER_WEB,
    GRBL_OWNER_TCP_9100,
    GRBL_OWNER_TCP_9101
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

/**
 * @brief Set UART baudrate.
 */
esp_err_t grbl_set_speed(uint32_t baudrate);

/**
 * @brief Get current UART baudrate.
 */
uint32_t grbl_get_speed(void);

/* ---------------------------------------------------------
 * Status
 * --------------------------------------------------------- */

/**
 * @brief Get GRBL Manager status.
 */
grbl_status_t grbl_get_status(void);

#endif /* GRBL_H */
