#ifndef __TCP_9101_H__
#define __TCP_9101_H__

#include "esp_err.h"

esp_err_t grbl_uart_set_speed(int baudrate);
void uart_rx_task(void *arg);
void tcp_9101_server_task(void *arg);

#endif // __TCP_9101_H__
