#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_littlefs.h"

#include "wifi_manager.h"
#include "grbl_web.h"
#include "console_web.h"
#include "macros_web.h"
#include "web_server.h"

#define LITTLEFS_BASE_PATH "/littlefs"
#define HTTP_ENABLE 1
#define HTTP_SERVER_PORT 80
#define HTTP_SERVER_MAX_URI_HANDLERS 48
#define HTTP_SERVER_LRU_PURGE 1

static const char *TAG = "WEB_SERVER";

static const char *guess_mime_type(const char *path)
{
    const char *ext = strrchr(path, '.');
    if (!ext) return "application/octet-stream";
    if (strcmp(ext, ".html") == 0 || strcmp(ext, ".htm") == 0) return "text/html; charset=utf-8";
    if (strcmp(ext, ".css") == 0) return "text/css; charset=utf-8";
    if (strcmp(ext, ".js") == 0) return "application/javascript; charset=utf-8";
    if (strcmp(ext, ".json") == 0) return "application/json; charset=utf-8";
    if (strcmp(ext, ".svg") == 0) return "image/svg+xml";
    if (strcmp(ext, ".png") == 0) return "image/png";
    if (strcmp(ext, ".jpg") == 0 || strcmp(ext, ".jpeg") == 0) return "image/jpeg";
    return "application/octet-stream";
}

static esp_err_t send_littlefs_file(httpd_req_t *req, const char *filepath)
{
    struct stat st;
    if (stat(filepath, &st) != 0) {
        ESP_LOGW(TAG, "Файл не знайдено у LittleFS: %s", filepath);
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "File not found");
        return ESP_FAIL;
    }

    FILE *file = fopen(filepath, "rb");
    if (!file) {
        ESP_LOGE(TAG, "Не вдалося відкрити файл: %s", filepath);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to open file");
        return ESP_FAIL;
    }

    httpd_resp_set_type(req, guess_mime_type(filepath));
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    char chunk[512];
    size_t read_bytes;
    esp_err_t err = ESP_OK;

    while ((read_bytes = fread(chunk, 1, sizeof(chunk), file)) > 0) {
        if (httpd_resp_send_chunk(req, chunk, read_bytes) != ESP_OK) {
            err = ESP_FAIL;
            break;
        }
    }

    fclose(file);
    if (err == ESP_OK) err = httpd_resp_send_chunk(req, NULL, 0);
    return err;
}

static esp_err_t favicon_get_handler(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t static_file_get_handler(httpd_req_t *req)
{
    char uri_clean[128] = {0};
    const char *query = strchr(req->uri, '?');
    const size_t uri_len = query ? (size_t)(query - req->uri) : strlen(req->uri);

    if (uri_len >= sizeof(uri_clean)) {
        httpd_resp_send_err(req, HTTPD_414_URI_TOO_LONG, "URI too long");
        return ESP_FAIL;
    }

    memcpy(uri_clean, req->uri, uri_len);
    uri_clean[uri_len] = '\0';

    if (strstr(uri_clean, "..") != NULL) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid path");
        return ESP_FAIL;
    }

    char filepath[192] = {0};
    if (strcmp(uri_clean, "/") == 0) {
        snprintf(filepath, sizeof(filepath), "%s/index.html", LITTLEFS_BASE_PATH);
    } else {
        snprintf(filepath, sizeof(filepath), "%s%s", LITTLEFS_BASE_PATH, uri_clean);
    }

    return send_littlefs_file(req, filepath);
}

esp_err_t web_server_start(httpd_handle_t *server)
{
#if !HTTP_ENABLE
    ESP_LOGE(TAG, "HTTP-сервер вимкнено конфігурацією");
    return ESP_OK;
#else
    if (!server) return ESP_ERR_INVALID_ARG;
    httpd_handle_t http_server = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.server_port = HTTP_SERVER_PORT;
    config.max_uri_handlers = HTTP_SERVER_MAX_URI_HANDLERS;
    config.lru_purge_enable = (HTTP_SERVER_LRU_PURGE != 0);

    esp_err_t err = httpd_start(&http_server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Не вдалося запустити HTTP-сервер: %s", esp_err_to_name(err));
        return err;
    }

    const httpd_uri_t web_routes[] = {
        { .uri = "/favicon.ico", .method = HTTP_GET, .handler = favicon_get_handler },
        { .uri = "/", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/index.html", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/network.html", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/pens.html", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/grbl.html", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/macros.html", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/console.html", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/css/style.css", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/js/app.js", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/js/console.js", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/js/macros.js", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/images/icon.ico", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/js/index.js", .method = HTTP_GET, .handler = static_file_get_handler },
        { .uri = "/js/network.js", .method = HTTP_GET, .handler = static_file_get_handler },
    };

    for (size_t i = 0; i < sizeof(web_routes) / sizeof(web_routes[0]); ++i) {
        err = httpd_register_uri_handler(http_server, &web_routes[i]);
        if (err != ESP_OK) break;
    }

    if (err == ESP_OK) err = wifi_manager_register_http_handlers(http_server);
    if (err == ESP_OK) err = grbl_web_register_http_handlers(http_server);
    if (err == ESP_OK) err = console_web_register_http_handlers(http_server);
    if (err == ESP_OK) err = macros_web_register_http_handlers(http_server);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Не вдалося зареєструвати HTTP handlers: %s", esp_err_to_name(err));
        httpd_stop(http_server);
        return err;
        return err;
    }

    *server = http_server;
    return ESP_OK;
#endif
}

void web_server_stop(httpd_handle_t *server)
{
    if (server && *server) {
        httpd_stop(*server);
        *server = NULL;
    }
}

