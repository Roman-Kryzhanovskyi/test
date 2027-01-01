/* GRBL Web API handlers  grbl.h*/

#ifndef GRBL_WEB_H
#define GRBL_WEB_H

#include "esp_err.h"
#include "esp_http_server.h"

/* Register GRBL HTTP API handlers */
esp_err_t grbl_web_register_http_handlers(httpd_handle_t server);

#endif /* GRBL_WEB_H */