#ifndef PRINTER_H
#define PRINTER_H

#include "esp_err.h"
#include "esp_http_server.h"
#include "printer_config.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t printer_start(void);
esp_err_t printer_register_http_handlers(httpd_handle_t server);

#ifdef __cplusplus
}
#endif

#endif /* PRINTER_H */
