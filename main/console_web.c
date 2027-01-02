#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "console_web.h"
#include "grbl.h"
#include "upper_gcode.h"
#include "cJSON.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define CONSOLE_QUEUE_SIZE       64
#define CONSOLE_LINE_SIZE        256
#define CONSOLE_BODY_SIZE        1024
#define CONSOLE_RESPONSE_MS      3000
#define CONSOLE_SESSION_MS       20000
#define CONSOLE_WATCHDOG_MS      1000

static const char *TAG = "CONSOLE_WEB";

typedef struct { char line[CONSOLE_LINE_SIZE]; } console_line_t;

static QueueHandle_t s_lines;
static SemaphoreHandle_t s_mutex;
static SemaphoreHandle_t s_command_mutex;
static bool s_connected;
static uint32_t s_session;
static uint32_t s_next_session = 1;
static TickType_t s_last_activity;

static void console_rx(const char *line, void *context)
{
    (void)context;
    if (!line || !s_lines) return;
    console_line_t item = {0};
    strncpy(item.line, line, sizeof(item.line) - 1);
    if (xQueueSend(s_lines, &item, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Console RX queue full; dropping line");
    }
}

static esp_err_t send_error(httpd_req_t *req, const char *http, const char *status)
{
    httpd_resp_set_status(req, http);
    httpd_resp_set_type(req, "application/json");
    char json[96];
    snprintf(json, sizeof(json), "{\"status\":\"%s\"}", status);
    return httpd_resp_sendstr(req, json);
}

static cJSON *read_json(httpd_req_t *req)
{
    if (!req->content_len || req->content_len >= CONSOLE_BODY_SIZE) return NULL;
    char body[CONSOLE_BODY_SIZE];
    size_t used = 0;
    while (used < req->content_len) {
        int n = httpd_req_recv(req, body + used, req->content_len - used);
        if (n <= 0) return NULL;
        used += (size_t)n;
    }
    body[used] = '\0';
    return cJSON_Parse(body);
}

static bool session_valid(const cJSON *root)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(root, "session");
    return s_connected && cJSON_IsNumber(v) &&
           v->valuedouble == (double)s_session;
}

static esp_err_t send_lines_json(httpd_req_t *req, const char *status, cJSON *lines)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) { cJSON_Delete(lines); return ESP_ERR_NO_MEM; }
    cJSON_AddStringToObject(root, "status", status);
    if (lines) cJSON_AddItemToObject(root, "lines", lines);
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out) return ESP_ERR_NO_MEM;
    httpd_resp_set_type(req, "application/json");
    esp_err_t err = httpd_resp_sendstr(req, out);
    free(out);
    return err;
}

static esp_err_t wait_for_ack(cJSON *lines)
{
    console_line_t item;
    for (;;) {
        if (xQueueReceive(s_lines, &item, pdMS_TO_TICKS(CONSOLE_RESPONSE_MS)) != pdTRUE)
            return ESP_ERR_TIMEOUT;
        cJSON *v = cJSON_CreateString(item.line);
        if (!v || !cJSON_AddItemToArray(lines, v)) {
            cJSON_Delete(v);
            return ESP_ERR_NO_MEM;
        }
        if (!strcmp(item.line, "ok")) return ESP_OK;
        if (!strncmp(item.line, "error:", 6) || !strncmp(item.line, "ALARM:", 6))
            return ESP_FAIL;
    }
}

static esp_err_t console_execute_prepared(const char *source, cJSON *lines)
{
    if (source[0] == '
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(CONSOLE_WATCHDOG_MS));
        if (xSemaphoreTake(s_command_mutex, 0) != pdTRUE) continue;
        if (xSemaphoreTake(s_mutex, 0) != pdTRUE) {
            xSemaphoreGive(s_command_mutex);
            continue;
        }
        if (s_connected &&
            (TickType_t)(xTaskGetTickCount() - s_last_activity) >= pdMS_TO_TICKS(CONSOLE_SESSION_MS)) {
            ESP_LOGW(TAG, "Console session expired");
            grbl_set_callback(GRBL_OWNER_WEB_CONSOLE, NULL, NULL);
            grbl_close(GRBL_OWNER_WEB_CONSOLE);
            s_connected = false;
            s_session = 0;
            xQueueReset(s_lines);
        }
        xSemaphoreGive(s_mutex);
        xSemaphoreGive(s_command_mutex);
    }
}

static esp_err_t connect_handler(httpd_req_t *req)
{
    cJSON *request = read_json(req);
    if (!request) return send_error(req, "400 Bad Request", "invalid_json");
    cJSON_Delete(request);

    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) return ESP_FAIL;
    if (s_connected) {
        xSemaphoreGive(s_mutex);
        return send_error(req, "409 Conflict", "already_connected");
    }
    esp_err_t err = grbl_open(GRBL_OWNER_WEB_CONSOLE, 0);
    if (err != ESP_OK) {
        xSemaphoreGive(s_mutex);
        return send_error(req, "409 Conflict", "busy");
    }
    xQueueReset(s_lines);
    err = grbl_set_callback(GRBL_OWNER_WEB_CONSOLE, console_rx, NULL);
    if (err != ESP_OK) {
        grbl_close(GRBL_OWNER_WEB_CONSOLE);
        xSemaphoreGive(s_mutex);
        return send_error(req, "500 Internal Server Error", "callback_error");
    }
    s_next_session++;
    if (!s_next_session) s_next_session = 1;
    s_session = s_next_session;
    s_connected = true;
    s_last_activity = xTaskGetTickCount();
    char json[96];
    snprintf(json, sizeof(json), "{\"status\":\"connected\",\"session\":%lu}", (unsigned long)s_session);
    xSemaphoreGive(s_mutex);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, json);
}

static esp_err_t disconnect_handler(httpd_req_t *req)
{
    cJSON *root = read_json(req);
    if (!root) return send_error(req, "400 Bad Request", "invalid_json");
    if (xSemaphoreTake(s_command_mutex, portMAX_DELAY) != pdTRUE) { cJSON_Delete(root); return ESP_FAIL; }
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {
        xSemaphoreGive(s_command_mutex); cJSON_Delete(root); return ESP_FAIL;
    }
    if (!session_valid(root)) {
        cJSON_Delete(root); xSemaphoreGive(s_mutex); xSemaphoreGive(s_command_mutex);
        return send_error(req, "409 Conflict", "stale_session");
    }
    cJSON_Delete(root);
    grbl_set_callback(GRBL_OWNER_WEB_CONSOLE, NULL, NULL);
    esp_err_t err = grbl_close(GRBL_OWNER_WEB_CONSOLE);
    if (err == ESP_OK) {
        s_connected = false; s_session = 0; xQueueReset(s_lines);
    }
    xSemaphoreGive(s_mutex);
    xSemaphoreGive(s_command_mutex);
    if (err != ESP_OK) return send_error(req, "500 Internal Server Error", "close_error");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"status\":\"disconnected\"}");
}

static esp_err_t heartbeat_handler(httpd_req_t *req)
{
    cJSON *root = read_json(req);
    if (!root) return send_error(req, "400 Bad Request", "invalid_json");
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) { cJSON_Delete(root); return ESP_FAIL; }
    bool valid = session_valid(root);
    cJSON_Delete(root);
    if (valid) s_last_activity = xTaskGetTickCount();
    xSemaphoreGive(s_mutex);
    if (!valid) return send_error(req, "409 Conflict", "stale_session");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
}

static esp_err_t send_handler(httpd_req_t *req)
{
    cJSON *root = read_json(req);
    if (!root) return send_error(req, "400 Bad Request", "invalid_json");
    const cJSON *cmd = cJSON_GetObjectItemCaseSensitive(root, "command");
    const cJSON *sid = cJSON_GetObjectItemCaseSensitive(root, "session");
    if (!cJSON_IsString(cmd) || !cmd->valuestring || !cJSON_IsNumber(sid) ||
        sid->valuedouble < 1 || sid->valuedouble > 4294967295.0 ||
        sid->valuedouble != (double)(uint32_t)sid->valuedouble) {
        cJSON_Delete(root);
        return send_error(req, "400 Bad Request", "invalid_parameters");
    }
    char command[130];
    size_t len = strlen(cmd->valuestring);
    if (!len || len > 127 || strchr(cmd->valuestring, '\r') || strchr(cmd->valuestring, '\n')) {
        cJSON_Delete(root);
        return send_error(req, "400 Bad Request", "invalid_command");
    }
    memcpy(command, cmd->valuestring, len);
    command[len] = '\0';
    uint32_t requested = (uint32_t)sid->valuedouble;
    cJSON_Delete(root);

    cJSON *lines = cJSON_CreateArray();
    if (!lines) return send_error(req, "500 Internal Server Error", "out_of_memory");
    if (xSemaphoreTake(s_command_mutex, portMAX_DELAY) != pdTRUE) { cJSON_Delete(lines); return ESP_FAIL; }
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {
        xSemaphoreGive(s_command_mutex); cJSON_Delete(lines); return ESP_FAIL;
    }
    if (!s_connected || requested != s_session) {
        xSemaphoreGive(s_mutex); xSemaphoreGive(s_command_mutex); cJSON_Delete(lines);
        return send_error(req, "409 Conflict", "disconnected");
    }
    s_last_activity = xTaskGetTickCount();
    xSemaphoreGive(s_mutex);
    xQueueReset(s_lines);
    esp_err_t tx = console_execute_prepared(command, lines);
    esp_err_t result = tx;
    const char *status = tx != ESP_OK ? "send_error" :
                         result == ESP_OK ? "ok" :
                         result == ESP_ERR_TIMEOUT ? "timeout" :
                         result == ESP_FAIL ? "grbl_error" : "response_error";
    xSemaphoreGive(s_command_mutex);
    if (result == ESP_ERR_TIMEOUT) httpd_resp_set_status(req, "504 Gateway Timeout");
    else if (tx != ESP_OK) httpd_resp_set_status(req, "500 Internal Server Error");
    return send_lines_json(req, status, lines);
}

static esp_err_t realtime_handler(httpd_req_t *req)
{
    cJSON *root = read_json(req);
    if (!root) return send_error(req, "400 Bad Request", "invalid_json");
    const cJSON *cmd = cJSON_GetObjectItemCaseSensitive(root, "command");
    const cJSON *sid = cJSON_GetObjectItemCaseSensitive(root, "session");
    if (!cJSON_IsString(cmd) || !cmd->valuestring ||
        !cJSON_IsNumber(sid) || sid->valuedouble != (double)(uint32_t)sid->valuedouble) {
        cJSON_Delete(root);
        return send_error(req, "400 Bad Request", "invalid_parameters");
    }
    uint8_t byte;
    if (!strcmp(cmd->valuestring, "jog_cancel")) byte = 0x85;
    else if (strlen(cmd->valuestring) == 1 && cmd->valuestring[0] == '?') byte = '?';
    else if (strlen(cmd->valuestring) == 1 && cmd->valuestring[0] == '!') byte = '!';
    else if (strlen(cmd->valuestring) == 1 && cmd->valuestring[0] == '~') byte = '~';
    else if (strlen(cmd->valuestring) == 1 && cmd->valuestring[0] == '\x18') byte = 0x18;
    else { cJSON_Delete(root); return send_error(req, "400 Bad Request", "unsupported_realtime_command"); }
    uint32_t requested = (uint32_t)sid->valuedouble;
    cJSON_Delete(root);

    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) return ESP_FAIL;
    if (!s_connected || requested != s_session) {
        xSemaphoreGive(s_mutex);
        return send_error(req, "409 Conflict", "disconnected");
    }
    s_last_activity = xTaskGetTickCount();
    xSemaphoreGive(s_mutex);
    esp_err_t err = grbl_send_data(GRBL_OWNER_WEB_CONSOLE, &byte, 1);
    if (err != ESP_OK) return send_error(req, "500 Internal Server Error", "send_error");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"status\":\"sent\"}");
}

static esp_err_t status_handler(httpd_req_t *req)
{
    cJSON *root = read_json(req);
    if (!root) return send_error(req, "400 Bad Request", "invalid_json");
    const cJSON *sid = cJSON_GetObjectItemCaseSensitive(root, "session");
    if (!cJSON_IsNumber(sid) || sid->valuedouble != (double)(uint32_t)sid->valuedouble) {
        cJSON_Delete(root);
        return send_error(req, "400 Bad Request", "invalid_session");
    }
    uint32_t requested = (uint32_t)sid->valuedouble;
    cJSON_Delete(root);
    cJSON *lines = cJSON_CreateArray();
    if (!lines) return send_error(req, "500 Internal Server Error", "out_of_memory");
    if (xSemaphoreTake(s_command_mutex, portMAX_DELAY) != pdTRUE) { cJSON_Delete(lines); return ESP_FAIL; }
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {
        xSemaphoreGive(s_command_mutex); cJSON_Delete(lines); return ESP_FAIL;
    }
    if (!s_connected || requested != s_session) {
        xSemaphoreGive(s_mutex); xSemaphoreGive(s_command_mutex); cJSON_Delete(lines);
        return send_error(req, "409 Conflict", "disconnected");
    }
    s_last_activity = xTaskGetTickCount();
    xSemaphoreGive(s_mutex);
    xQueueReset(s_lines);
    const uint8_t query = '?';
    esp_err_t tx = grbl_send_data(GRBL_OWNER_WEB_CONSOLE, &query, 1);
    esp_err_t result = tx;
    console_line_t item;
    if (tx == ESP_OK) {
        result = ESP_ERR_TIMEOUT;
        if (xQueueReceive(s_lines, &item, pdMS_TO_TICKS(1000)) == pdTRUE) {
            cJSON_AddItemToArray(lines, cJSON_CreateString(item.line));
            result = ESP_OK;
        }
    }
    xSemaphoreGive(s_command_mutex);
    const char *status = result == ESP_OK ? "ok" : result == ESP_ERR_TIMEOUT ? "timeout" : "send_error";
    return send_lines_json(req, status, lines);
}

esp_err_t console_web_register_http_handlers(httpd_handle_t server)
{
    if (!server || s_mutex || s_lines) return ESP_ERR_INVALID_STATE;
    s_lines = xQueueCreate(CONSOLE_QUEUE_SIZE, sizeof(console_line_t));
    s_mutex = xSemaphoreCreateMutex();
    s_command_mutex = xSemaphoreCreateMutex();
    if (!s_lines || !s_mutex || !s_command_mutex) return ESP_ERR_NO_MEM;
    if (xTaskCreate(watchdog_task, "console_watchdog", 3072, NULL, 5, NULL) != pdPASS)
        return ESP_ERR_NO_MEM;

    const httpd_uri_t routes[] = {
        { .uri="/api/console/connect", .method=HTTP_POST, .handler=connect_handler },
        { .uri="/api/console/disconnect", .method=HTTP_POST, .handler=disconnect_handler },
        { .uri="/api/console/send", .method=HTTP_POST, .handler=send_handler },
        { .uri="/api/console/realtime", .method=HTTP_POST, .handler=realtime_handler },
        { .uri="/api/console/status", .method=HTTP_POST, .handler=status_handler },
        { .uri="/api/console/heartbeat", .method=HTTP_POST, .handler=heartbeat_handler },
    };
    for (size_t i = 0; i < sizeof(routes)/sizeof(routes[0]); ++i) {
        esp_err_t err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) return err;
    }
    ESP_LOGI(TAG, "Console API registered");
    return ESP_OK;
}
) {
        char raw[UPPER_GCODE_COMMAND_SIZE];
        int n = snprintf(raw, sizeof(raw), "%s\n", source);
        if (n <= 0 || n >= sizeof(raw)) return ESP_ERR_INVALID_SIZE;
        esp_err_t err = grbl_send(GRBL_OWNER_WEB_CONSOLE, raw);
        return err == ESP_OK ? wait_for_ack(lines) : err;
    }

    upper_gcode_result_t prepared;
    esp_err_t err = upper_gcode_prepare(source, &prepared);
    if (err != ESP_OK) return err;
    for (size_t i = 0; i < prepared.count; ++i) {
        char command[UPPER_GCODE_COMMAND_SIZE + 2];
        int n = snprintf(command, sizeof(command), "%s\n", prepared.commands[i]);
        if (n <= 0 || n >= sizeof(command)) return ESP_ERR_INVALID_SIZE;
        err = grbl_send(GRBL_OWNER_WEB_CONSOLE, command);
        if (err != ESP_OK) return err;
        err = wait_for_ack(lines);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}

static void watchdog_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(CONSOLE_WATCHDOG_MS));
        if (xSemaphoreTake(s_command_mutex, 0) != pdTRUE) continue;
        if (xSemaphoreTake(s_mutex, 0) != pdTRUE) {
            xSemaphoreGive(s_command_mutex);
            continue;
        }
        if (s_connected &&
            (TickType_t)(xTaskGetTickCount() - s_last_activity) >= pdMS_TO_TICKS(CONSOLE_SESSION_MS)) {
            ESP_LOGW(TAG, "Console session expired");
            grbl_set_callback(GRBL_OWNER_WEB_CONSOLE, NULL, NULL);
            grbl_close(GRBL_OWNER_WEB_CONSOLE);
            s_connected = false;
            s_session = 0;
            xQueueReset(s_lines);
        }
        xSemaphoreGive(s_mutex);
        xSemaphoreGive(s_command_mutex);
    }
}

static esp_err_t connect_handler(httpd_req_t *req)
{
    cJSON *request = read_json(req);
    if (!request) return send_error(req, "400 Bad Request", "invalid_json");
    cJSON_Delete(request);

    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) return ESP_FAIL;
    if (s_connected) {
        xSemaphoreGive(s_mutex);
        return send_error(req, "409 Conflict", "already_connected");
    }
    esp_err_t err = grbl_open(GRBL_OWNER_WEB_CONSOLE, 0);
    if (err != ESP_OK) {
        xSemaphoreGive(s_mutex);
        return send_error(req, "409 Conflict", "busy");
    }
    xQueueReset(s_lines);
    err = grbl_set_callback(GRBL_OWNER_WEB_CONSOLE, console_rx, NULL);
    if (err != ESP_OK) {
        grbl_close(GRBL_OWNER_WEB_CONSOLE);
        xSemaphoreGive(s_mutex);
        return send_error(req, "500 Internal Server Error", "callback_error");
    }
    s_next_session++;
    if (!s_next_session) s_next_session = 1;
    s_session = s_next_session;
    s_connected = true;
    s_last_activity = xTaskGetTickCount();
    char json[96];
    snprintf(json, sizeof(json), "{\"status\":\"connected\",\"session\":%lu}", (unsigned long)s_session);
    xSemaphoreGive(s_mutex);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, json);
}

static esp_err_t disconnect_handler(httpd_req_t *req)
{
    cJSON *root = read_json(req);
    if (!root) return send_error(req, "400 Bad Request", "invalid_json");
    if (xSemaphoreTake(s_command_mutex, portMAX_DELAY) != pdTRUE) { cJSON_Delete(root); return ESP_FAIL; }
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {
        xSemaphoreGive(s_command_mutex); cJSON_Delete(root); return ESP_FAIL;
    }
    if (!session_valid(root)) {
        cJSON_Delete(root); xSemaphoreGive(s_mutex); xSemaphoreGive(s_command_mutex);
        return send_error(req, "409 Conflict", "stale_session");
    }
    cJSON_Delete(root);
    grbl_set_callback(GRBL_OWNER_WEB_CONSOLE, NULL, NULL);
    esp_err_t err = grbl_close(GRBL_OWNER_WEB_CONSOLE);
    if (err == ESP_OK) {
        s_connected = false; s_session = 0; xQueueReset(s_lines);
    }
    xSemaphoreGive(s_mutex);
    xSemaphoreGive(s_command_mutex);
    if (err != ESP_OK) return send_error(req, "500 Internal Server Error", "close_error");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"status\":\"disconnected\"}");
}

static esp_err_t heartbeat_handler(httpd_req_t *req)
{
    cJSON *root = read_json(req);
    if (!root) return send_error(req, "400 Bad Request", "invalid_json");
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) { cJSON_Delete(root); return ESP_FAIL; }
    bool valid = session_valid(root);
    cJSON_Delete(root);
    if (valid) s_last_activity = xTaskGetTickCount();
    xSemaphoreGive(s_mutex);
    if (!valid) return send_error(req, "409 Conflict", "stale_session");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
}

static esp_err_t send_handler(httpd_req_t *req)
{
    cJSON *root = read_json(req);
    if (!root) return send_error(req, "400 Bad Request", "invalid_json");
    const cJSON *cmd = cJSON_GetObjectItemCaseSensitive(root, "command");
    const cJSON *sid = cJSON_GetObjectItemCaseSensitive(root, "session");
    if (!cJSON_IsString(cmd) || !cmd->valuestring || !cJSON_IsNumber(sid) ||
        sid->valuedouble < 1 || sid->valuedouble > 4294967295.0 ||
        sid->valuedouble != (double)(uint32_t)sid->valuedouble) {
        cJSON_Delete(root);
        return send_error(req, "400 Bad Request", "invalid_parameters");
    }
    char command[130];
    size_t len = strlen(cmd->valuestring);
    if (!len || len > 127 || strchr(cmd->valuestring, '\r') || strchr(cmd->valuestring, '\n')) {
        cJSON_Delete(root);
        return send_error(req, "400 Bad Request", "invalid_command");
    }
    memcpy(command, cmd->valuestring, len);
    command[len++] = '\n';
    command[len] = '\0';
    uint32_t requested = (uint32_t)sid->valuedouble;
    cJSON_Delete(root);

    cJSON *lines = cJSON_CreateArray();
    if (!lines) return send_error(req, "500 Internal Server Error", "out_of_memory");
    if (xSemaphoreTake(s_command_mutex, portMAX_DELAY) != pdTRUE) { cJSON_Delete(lines); return ESP_FAIL; }
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {
        xSemaphoreGive(s_command_mutex); cJSON_Delete(lines); return ESP_FAIL;
    }
    if (!s_connected || requested != s_session) {
        xSemaphoreGive(s_mutex); xSemaphoreGive(s_command_mutex); cJSON_Delete(lines);
        return send_error(req, "409 Conflict", "disconnected");
    }
    s_last_activity = xTaskGetTickCount();
    xSemaphoreGive(s_mutex);
    xQueueReset(s_lines);
    esp_err_t tx = grbl_send(GRBL_OWNER_WEB_CONSOLE, command);
    esp_err_t result = tx == ESP_OK ? wait_for_ack(lines) : tx;
    const char *status = tx != ESP_OK ? "send_error" :
                         result == ESP_OK ? "ok" :
                         result == ESP_ERR_TIMEOUT ? "timeout" :
                         result == ESP_FAIL ? "grbl_error" : "response_error";
    xSemaphoreGive(s_command_mutex);
    if (result == ESP_ERR_TIMEOUT) httpd_resp_set_status(req, "504 Gateway Timeout");
    else if (tx != ESP_OK) httpd_resp_set_status(req, "500 Internal Server Error");
    return send_lines_json(req, status, lines);
}

static esp_err_t realtime_handler(httpd_req_t *req)
{
    cJSON *root = read_json(req);
    if (!root) return send_error(req, "400 Bad Request", "invalid_json");
    const cJSON *cmd = cJSON_GetObjectItemCaseSensitive(root, "command");
    const cJSON *sid = cJSON_GetObjectItemCaseSensitive(root, "session");
    if (!cJSON_IsString(cmd) || !cmd->valuestring ||
        !cJSON_IsNumber(sid) || sid->valuedouble != (double)(uint32_t)sid->valuedouble) {
        cJSON_Delete(root);
        return send_error(req, "400 Bad Request", "invalid_parameters");
    }
    uint8_t byte;
    if (!strcmp(cmd->valuestring, "jog_cancel")) byte = 0x85;
    else if (strlen(cmd->valuestring) == 1 && cmd->valuestring[0] == '?') byte = '?';
    else if (strlen(cmd->valuestring) == 1 && cmd->valuestring[0] == '!') byte = '!';
    else if (strlen(cmd->valuestring) == 1 && cmd->valuestring[0] == '~') byte = '~';
    else if (strlen(cmd->valuestring) == 1 && cmd->valuestring[0] == '\x18') byte = 0x18;
    else { cJSON_Delete(root); return send_error(req, "400 Bad Request", "unsupported_realtime_command"); }
    uint32_t requested = (uint32_t)sid->valuedouble;
    cJSON_Delete(root);

    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) return ESP_FAIL;
    if (!s_connected || requested != s_session) {
        xSemaphoreGive(s_mutex);
        return send_error(req, "409 Conflict", "disconnected");
    }
    s_last_activity = xTaskGetTickCount();
    xSemaphoreGive(s_mutex);
    esp_err_t err = grbl_send_data(GRBL_OWNER_WEB_CONSOLE, &byte, 1);
    if (err != ESP_OK) return send_error(req, "500 Internal Server Error", "send_error");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"status\":\"sent\"}");
}

static esp_err_t status_handler(httpd_req_t *req)
{
    cJSON *root = read_json(req);
    if (!root) return send_error(req, "400 Bad Request", "invalid_json");
    const cJSON *sid = cJSON_GetObjectItemCaseSensitive(root, "session");
    if (!cJSON_IsNumber(sid) || sid->valuedouble != (double)(uint32_t)sid->valuedouble) {
        cJSON_Delete(root);
        return send_error(req, "400 Bad Request", "invalid_session");
    }
    uint32_t requested = (uint32_t)sid->valuedouble;
    cJSON_Delete(root);
    cJSON *lines = cJSON_CreateArray();
    if (!lines) return send_error(req, "500 Internal Server Error", "out_of_memory");
    if (xSemaphoreTake(s_command_mutex, portMAX_DELAY) != pdTRUE) { cJSON_Delete(lines); return ESP_FAIL; }
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {
        xSemaphoreGive(s_command_mutex); cJSON_Delete(lines); return ESP_FAIL;
    }
    if (!s_connected || requested != s_session) {
        xSemaphoreGive(s_mutex); xSemaphoreGive(s_command_mutex); cJSON_Delete(lines);
        return send_error(req, "409 Conflict", "disconnected");
    }
    s_last_activity = xTaskGetTickCount();
    xSemaphoreGive(s_mutex);
    xQueueReset(s_lines);
    const uint8_t query = '?';
    esp_err_t tx = grbl_send_data(GRBL_OWNER_WEB_CONSOLE, &query, 1);
    esp_err_t result = tx;
    console_line_t item;
    if (tx == ESP_OK) {
        result = ESP_ERR_TIMEOUT;
        if (xQueueReceive(s_lines, &item, pdMS_TO_TICKS(1000)) == pdTRUE) {
            cJSON_AddItemToArray(lines, cJSON_CreateString(item.line));
            result = ESP_OK;
        }
    }
    xSemaphoreGive(s_command_mutex);
    const char *status = result == ESP_OK ? "ok" : result == ESP_ERR_TIMEOUT ? "timeout" : "send_error";
    return send_lines_json(req, status, lines);
}

esp_err_t console_web_register_http_handlers(httpd_handle_t server)
{
    if (!server || s_mutex || s_lines) return ESP_ERR_INVALID_STATE;
    s_lines = xQueueCreate(CONSOLE_QUEUE_SIZE, sizeof(console_line_t));
    s_mutex = xSemaphoreCreateMutex();
    s_command_mutex = xSemaphoreCreateMutex();
    if (!s_lines || !s_mutex || !s_command_mutex) return ESP_ERR_NO_MEM;
    if (xTaskCreate(watchdog_task, "console_watchdog", 3072, NULL, 5, NULL) != pdPASS)
        return ESP_ERR_NO_MEM;

    const httpd_uri_t routes[] = {
        { .uri="/api/console/connect", .method=HTTP_POST, .handler=connect_handler },
        { .uri="/api/console/disconnect", .method=HTTP_POST, .handler=disconnect_handler },
        { .uri="/api/console/send", .method=HTTP_POST, .handler=send_handler },
        { .uri="/api/console/realtime", .method=HTTP_POST, .handler=realtime_handler },
        { .uri="/api/console/status", .method=HTTP_POST, .handler=status_handler },
        { .uri="/api/console/heartbeat", .method=HTTP_POST, .handler=heartbeat_handler },
    };
    for (size_t i = 0; i < sizeof(routes)/sizeof(routes[0]); ++i) {
        esp_err_t err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) return err;
    }
    ESP_LOGI(TAG, "Console API registered");
    return ESP_OK;
}
