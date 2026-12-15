#ifndef PRINTER_UPNP_H
#define PRINTER_UPNP_H

#include "esp_err.h"
#include "esp_http_server.h"
#include "printer_config.h"

esp_err_t upnp_start(void);
esp_err_t upnp_stop(void);
esp_err_t upnp_register_http_handlers(httpd_handle_t server);

#endif /* PRINTER_UPNP_H */