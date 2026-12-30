#ifndef GRBL_H
#define GRBL_H

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

/* Хто зараз використовує UART */
typedef enum {
    GRBL_OWNER_NONE = 0,
    GRBL_OWNER_WEB,
    GRBL_OWNER_TCP_9100,
    GRBL_OWNER_TCP_9101
} grbl_owner_t;

/* Ініціалізація GRBL UART з параметрами з NVS */
esp_err_t grbl_init(void);

/* Зміна швидкості UART із збереженням у NVS */
esp_err_t grbl_set_baudrate(uint32_t baudrate);

/* Отримання ексклюзивного доступу до UART */
esp_err_t grbl_acquire(grbl_owner_t owner, uint32_t timeout_ms);

/* Звільнення UART */
esp_err_t grbl_release(grbl_owner_t owner);

/* Передавання даних у GRBL */
esp_err_t grbl_write(grbl_owner_t owner,
                     const uint8_t *data,
                     size_t length);

/* Отримання даних від GRBL */
int grbl_read(grbl_owner_t owner,
              uint8_t *buffer,
              size_t length,
              uint32_t timeout_ms);

/* Поточна швидкість UART */
uint32_t grbl_get_baudrate(void);

/* Поточний власник UART */
grbl_owner_t grbl_get_owner(void);

#endif /* GRBL_H */
