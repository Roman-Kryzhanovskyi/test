#ifndef PRINTER_UPNP_H
#define PRINTER_UPNP_H

#include "esp_err.h"
#include "esp_http_server.h"
#include "printer_config.h"

#define UPNP_PORT 1900

esp_err_t upnp_start(httpd_handle_t http_server);
esp_err_t upnp_stop(void);

#endif /* PRINTER_UPNP_H */
