#ifndef TCP_9101_H
#define TCP_9101_H

#include "esp_err.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t tcp_9101_start(void);
void tcp_9101_stop(void);
bool tcp_9101_is_stopped(void);

#ifdef __cplusplus
}
#endif

#endif
