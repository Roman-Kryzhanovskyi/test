#ifndef __PRINTER_MDNS_H__
#define __PRINTER_MDNS_H__

#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include "wifi_manager.h"
#include "mdns.h"
#include "esp_log.h"
#include "esp_err.h"
// #include "esp_netif.h"
// #include "lwip/sockets.h"
// #include "esp_http_server.h"
#include "printer_config.h"

esp_err_t mdns_start(bool hpgl_enabled, bool grbl_enabled);
void mdns_stop(void);

#endif  // end __PRINTER_MDNS_H__
