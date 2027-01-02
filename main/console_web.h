#ifndef CONSOLE_WEB_H
#define CONSOLE_WEB_H

#include "esp_err.h"
#include "esp_http_server.h"

esp_err_t console_web_register_http_handlers(httpd_handle_t server);

#endif
