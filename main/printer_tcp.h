#ifndef PRINTER_TCP_H
#define PRINTER_TCP_H

#include <stdint.h>
#include "network_printer/printer_config.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t port;
    uint32_t task_stack_size;
    uint32_t task_priority;
    uint32_t rx_buffer_size;
} printer_tcp_config_t;

esp_err_t printer_tcp_start(const printer_tcp_config_t *config);

#ifdef __cplusplus
}
#endif

#endif /* PRINTER_TCP_H */
