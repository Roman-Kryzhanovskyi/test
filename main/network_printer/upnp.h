#ifndef UPNP_PRINTER_H
#define UPNP_PRINTER_H

#include "esp_err.h"
#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t upnp_start(void);
esp_err_t upnp_register_http_handlers(httpd_handle_t server);

#ifdef __cplusplus
}
#endif

#endif /* UPNP_PRINTER_H */
