#include "macros_web.h"

#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_log.h"
#include "gcode_macros.h"

#define MACROS_BODY_MAX 768
static const char *TAG = "MACROS_WEB";

static cJSON *read_request_json(httpd_req_t *req)
{
    if (!req->content_len || req->content_len >= MACROS_BODY_MAX) return NULL;
    char body[MACROS_BODY_MAX];
    size_t used = 0;
    while (used < req->content_len) {
        int n = httpd_req_recv(req, body + used, req->content_len - used);
        if (n <= 0) return NULL;
        used += (size_t)n;
    }
    body[used] = 0;
    return cJSON_Parse(body);
}

static esp_err_t send_json(httpd_req_t *req, cJSON *root)
{
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out) return ESP_ERR_NO_MEM;
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, out);
    free(out);
    return err;
}

static esp_err_t macros_get(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *items = cJSON_CreateArray();
    if (!root || !items) { cJSON_Delete(root); cJSON_Delete(items); return ESP_ERR_NO_MEM; }
    for (size_t i = 0; i < GCODE_MACRO_COUNT; ++i) {
        gcode_macro_t macro;
        if (gcode_macros_get(i, &macro) != ESP_OK) continue;
        cJSON *item = cJSON_CreateObject();
        if (!item) continue;
        cJSON_AddStringToObject(item, "code", macro.code);
        cJSON_AddStringToObject(item, "body", macro.body);
        cJSON_AddItemToArray(items, item);
    }
    cJSON_AddItemToObject(root, "macros", items);
    cJSON_AddNumberToObject(root, "capacity", GCODE_MACRO_COUNT);
    return send_json(req, root);
}

static esp_err_t macros_post(httpd_req_t *req)
{
    cJSON *root = read_request_json(req);
    if (!root) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "{\"status\":\"invalid_json\"}");
    }
    const cJSON *code = cJSON_GetObjectItemCaseSensitive(root, "code");
    const cJSON *body = cJSON_GetObjectItemCaseSensitive(root, "body");
    if (!cJSON_IsString(code) || !cJSON_IsString(body)) {
        cJSON_Delete(root);
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "{\"status\":\"invalid_parameters\"}");
    }
    esp_err_t err = gcode_macros_set(code->valuestring, body->valuestring);
    cJSON_Delete(root);
    if (err != ESP_OK) {
        httpd_resp_set_status(req, err == ESP_ERR_NO_MEM ? "507 Insufficient Storage" : "400 Bad Request");
        ESP_LOGW(TAG, "Macro save failed: %s", esp_err_to_name(err));
        return httpd_resp_sendstr(req, "{\"status\":\"save_failed\"}");
    }
    return httpd_resp_sendstr(req, "{\"status\":\"saved\"}");
}

static esp_err_t macros_delete(httpd_req_t *req)
{
    cJSON *root = read_request_json(req);
    if (!root) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "{\"status\":\"invalid_json\"}");
    }
    const cJSON *code = cJSON_GetObjectItemCaseSensitive(root, "code");
    if (!cJSON_IsString(code)) {
        cJSON_Delete(root);
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "{\"status\":\"invalid_parameters\"}");
    }
    esp_err_t err = gcode_macros_delete(code->valuestring);
    cJSON_Delete(root);
    if (err != ESP_OK) {
        httpd_resp_set_status(req, "404 Not Found");
        return httpd_resp_sendstr(req, "{\"status\":\"not_found\"}");
    }
    return httpd_resp_sendstr(req, "{\"status\":\"deleted\"}");
}

esp_err_t macros_web_register_http_handlers(httpd_handle_t server)
{
    if (!server) return ESP_ERR_INVALID_ARG;
    const httpd_uri_t routes[] = {
        { .uri = "/api/macros", .method = HTTP_GET, .handler = macros_get },
        { .uri = "/api/macros", .method = HTTP_POST, .handler = macros_post },
        { .uri = "/api/macros", .method = HTTP_DELETE, .handler = macros_delete },
    };
    for (size_t i = 0; i < sizeof(routes)/sizeof(routes[0]); ++i) {
        esp_err_t err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) return err;
    }
    ESP_LOGI(TAG, "Macro HTTP handlers registered");
    return ESP_OK;
}
