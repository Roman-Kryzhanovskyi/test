#ifndef __PRINTER_H__
#define __PRINTER_H__

#include <stdbool.h>
// #include "esp_log.h"
#include "esp_err.h"
// #include "esp_netif.h"
// #include "lwip/sockets.h"
#include "esp_http_server.h"
#include "printer_config.h"
#include "printer_mdns.h"
#include "printer_upnp.h"


esp_err_t printer_start(httpd_handle_t http_server,
                         bool hpgl_enabled,
                         bool grbl_enabled);
void printer_stop(void);

#endif /* __PRINTER_H__ end */
