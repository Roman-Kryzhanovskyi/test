#ifndef __TCP_9100_H__
#define __TCP_9100_H__

#include <stdint.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include "esp_log.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"


#ifndef PRINT_PORT
#define PRINT_PORT 9100
#endif
#ifndef PRINTER_TCP_TASK_STACK_SIZE
#define PRINTER_TCP_TASK_STACK_SIZE 4096
#endif
#ifndef PRINTER_TCP_TASK_PRIORITY
#define PRINTER_TCP_TASK_PRIORITY 5
#endif
#ifndef PRINTER_TCP_RX_BUFFER_SIZE
#define PRINTER_TCP_RX_BUFFER_SIZE 512
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t port;
    uint32_t task_stack_size;
    uint32_t task_priority;
    uint32_t rx_buffer_size;
} printer_tcp_config_t;

esp_err_t tcp_9100_start(const printer_tcp_config_t *config);
void tcp_9100_stop(void);
bool tcp_9100_is_stopped(void);

#ifdef __cplusplus
}
#endif

#endif /* __TCP_9100_H__ end */
