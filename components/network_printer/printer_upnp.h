#ifndef __UPNP_H__
#define __UPNP_H__

#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include "wifi_manager.h"
// #include "esp_log.h"
#include "esp_err.h"
#include "esp_netif.h"
#include "lwip/sockets.h"
#include "esp_http_server.h"
#include "printer_config.h"

#define UPNP_PORT 1900

esp_err_t upnp_start(void);
esp_err_t upnp_register_http_handlers(httpd_handle_t server);

#endif // END __UPNP_H__
