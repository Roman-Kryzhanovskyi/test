#ifndef MACROS_WEB_H
#define MACROS_WEB_H
#include "esp_err.h"
#include "esp_http_server.h"
esp_err_t macros_web_register_http_handlers(httpd_handle_t server);
#endif
