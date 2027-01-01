/* tcp_9101.h TCP 9101 Server */

#ifndef __TCP_9101_H__
#define __TCP_9101_H__

#include "esp_err.h"

void uart_rx_task(void *arg);
void tcp_9101_server_task(void *arg);

#endif // __TCP_9101_H__
