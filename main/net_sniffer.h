#ifndef NET_SNIFFER_H
#define NET_SNIFFER_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifndef NET_SNIFFER_LOG_UDP
#define NET_SNIFFER_LOG_UDP 1
#endif
#ifndef NET_SNIFFER_LOG_TCP
#define NET_SNIFFER_LOG_TCP 1
#endif
#ifndef NET_SNIFFER_UDP_IGNORE_PORT_1
#define NET_SNIFFER_UDP_IGNORE_PORT_1 53
#endif
#ifndef NET_SNIFFER_UDP_IGNORE_PORT_2
#define NET_SNIFFER_UDP_IGNORE_PORT_2 5353
#endif
#ifndef NET_SNIFFER_TCP_DETAIL_PORT
#define NET_SNIFFER_TCP_DETAIL_PORT 80
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool log_udp;
    bool log_tcp;
    uint16_t udp_ignore_port_1;
    uint16_t udp_ignore_port_2;
    uint16_t tcp_detail_port;
} net_sniffer_config_t;

/* Встановлює обгортку над input STA netif, після логування передає pbuf далі. */
esp_err_t net_sniffer_start(const net_sniffer_config_t *config);
esp_err_t net_sniffer_stop(void);

#ifdef __cplusplus
}
#endif

#endif /* NET_SNIFFER_H */
