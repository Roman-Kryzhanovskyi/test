#ifndef WEB_SERVER_H
#define WEB_SERVER_H

#include "esp_err.h"
#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t web_server_start(httpd_handle_t *server);
void web_server_stop(httpd_handle_t *server);

#ifdef __cplusplus
}
#endif

#endif
