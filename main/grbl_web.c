/* grbl_web.c - GRBL Web interface */

#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>

#include "grbl_web.h"
#include "grbl.h"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include "esp_log.h"
#include "cJSON.h"
#include "nvs.h"

/* ---------------------------------------------------------
 * Configuration
 * --------------------------------------------------------- */

#define GRBL_WEB_RESPONSE_QUEUE_SIZE  64
#define GRBL_WEB_LINE_SIZE            256
#define GRBL_WEB_COMMAND_SIZE         128
#define GRBL_WEB_REQUEST_SIZE         2048
#define GRBL_WEB_RESPONSE_TIMEOUT_MS  3000
#define GRBL_WEB_SESSION_TIMEOUT_MS   20000
#define GRBL_WEB_WATCHDOG_PERIOD_MS   1000

/* ---------------------------------------------------------
 * Private data
 * --------------------------------------------------------- */

static const char *TAG = "GRBL_WEB";

typedef struct {
    char line[GRBL_WEB_LINE_SIZE];
} grbl_web_response_t;

static QueueHandle_t s_response_queue = NULL;
static SemaphoreHandle_t s_mutex = NULL;
static bool s_connected = false;
static uint32_t s_session_id = 0;
static uint32_t s_next_session_id = 1;
static TickType_t s_last_activity = 0;
static TaskHandle_t s_watchdog_task = NULL;

/* ---------------------------------------------------------
 * WEB session watchdog
 * --------------------------------------------------------- */

static void grbl_web_watchdog_task(void *arg)
{
    (void)arg;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(GRBL_WEB_WATCHDOG_PERIOD_MS));

        if (xSemaphoreTake(s_mutex, 0) != pdTRUE) {
            continue;
        }

        if (s_connected &&
            (TickType_t)(xTaskGetTickCount() - s_last_activity) >=
                pdMS_TO_TICKS(GRBL_WEB_SESSION_TIMEOUT_MS)) {

            ESP_LOGW(TAG, "WEB GRBL session expired");

            grbl_set_callback(GRBL_OWNER_WEB_SETTINGS, NULL, NULL);
            grbl_close(GRBL_OWNER_WEB_SETTINGS);

            s_connected = false;
            s_session_id = 0;
            s_last_activity = 0;
            xQueueReset(s_response_queue);
        }

        xSemaphoreGive(s_mutex);
    }
}

/* Extract and validate session token from a JSON object. */
static bool grbl_web_session_matches(const cJSON *root)
{
    const cJSON *session = cJSON_GetObjectItemCaseSensitive(root, "session");

    return cJSON_IsNumber(session) &&
           session->valuedouble >= 1 &&
           session->valuedouble <= 4294967295.0 &&
           session->valuedouble == (double)s_session_id &&
           s_connected;
}

/* ---------------------------------------------------------
 * HTTP response helper
 * --------------------------------------------------------- */

static esp_err_t grbl_web_send_error(
    httpd_req_t *req,
    const char *http_status,
    const char *json_status)
{
    httpd_resp_set_status(req, http_status);
    httpd_resp_set_type(req, "application/json");

    cJSON *root = cJSON_CreateObject();

    if (root == NULL) {
        return ESP_ERR_NO_MEM;
    }

    cJSON_AddStringToObject(root, "status", json_status);

    char *json = cJSON_PrintUnformatted(root);

    cJSON_Delete(root);

    if (json == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = httpd_resp_sendstr(req, json);

    free(json);

    return err;
}

/* ---------------------------------------------------------
 * GRBL RX callback
 * --------------------------------------------------------- */

static void grbl_web_rx_callback(const char *line, void *context)
{
    (void)context;

    if (line == NULL || s_response_queue == NULL) {
        return;
    }

    grbl_web_response_t response = {0};

    strncpy(
        response.line,
        line,
        sizeof(response.line) - 1
    );

    if (xQueueSend(s_response_queue, &response, 0) != pdTRUE) {
        ESP_LOGE(TAG, "WEB response queue overflow");
    }
}

/* ---------------------------------------------------------
 * Wait for GRBL response
 *
 * Collects all response lines until:
 *   ok
 *   error:
 *   ALARM:
 * --------------------------------------------------------- */

static esp_err_t grbl_web_wait_response(cJSON *lines)
{
    if (lines == NULL || s_response_queue == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    grbl_web_response_t response;

    for (;;) {

        if (xQueueReceive(
                s_response_queue,
                &response,
                pdMS_TO_TICKS(GRBL_WEB_RESPONSE_TIMEOUT_MS)
            ) != pdTRUE) {

            ESP_LOGW(TAG, "GRBL response timeout");

            return ESP_ERR_TIMEOUT;
        }

        cJSON *item = cJSON_CreateString(response.line);

        if (item == NULL) {
            return ESP_ERR_NO_MEM;
        }

        if (!cJSON_AddItemToArray(lines, item)) {
            cJSON_Delete(item);
            return ESP_ERR_NO_MEM;
        }

        ESP_LOGD(TAG, "WEB RX: %s", response.line);

        if (strcmp(response.line, "ok") == 0) {
            return ESP_OK;
        }

        if (strncmp(response.line, "error:", 6) == 0 ||
            strncmp(response.line, "ALARM:", 6) == 0) {

            return ESP_FAIL;
        }
    }
}

/* ---------------------------------------------------------
 * Reset GRBL and unlock the controller.
 *
 * Ctrl-X is a realtime byte and must not have a newline.
 * After reset, wait for the controller startup sequence,
 * then send $X and wait for its acknowledgement.
 * --------------------------------------------------------- */

#define GRBL_WEB_RESET_SETTLE_MS  1000
#define GRBL_WEB_UNLOCK_SETTLE_MS 250

/*
 * =========================================================
 * HARDWARE RESET PLACEHOLDER
 *
 * Later, when the ESP32 reset wire is connected to the GRBL
 * controller, insert the GPIO pulse here:
 *
 *   gpio_set_level(GRBL_RESET_GPIO, 0);
 *   vTaskDelay(pdMS_TO_TICKS(GRBL_RESET_PULSE_MS));
 *   gpio_set_level(GRBL_RESET_GPIO, 1);
 *
 * GPIO configuration and active polarity will be added after
 * the physical pin and reset circuit are chosen.
 * =========================================================
 */
static void grbl_web_hardware_reset_placeholder(void)
{
    /* TODO: physical GRBL reset GPIO pulse goes here. */
}

static esp_err_t grbl_web_reset_unlock(void)
{
    const uint8_t reset_command = 0x18;
    esp_err_t err;
    cJSON *lines;

    /* Future physical reset pulse; currently a no-op placeholder. */
    grbl_web_hardware_reset_placeholder();

    xQueueReset(s_response_queue);

    err = grbl_send_data(
        GRBL_OWNER_WEB_SETTINGS,
        &reset_command,
        sizeof(reset_command)
    );

    if (err != ESP_OK) {
        return err;
    }

    /* Allow GRBL to restart and finish its startup banner. */
    vTaskDelay(pdMS_TO_TICKS(GRBL_WEB_RESET_SETTLE_MS));

    /* Discard startup text; the next transaction is $X. */
    xQueueReset(s_response_queue);

    err = grbl_send(GRBL_OWNER_WEB_SETTINGS, "$X\n");
    if (err != ESP_OK) {
        return err;
    }

    lines = cJSON_CreateArray();
    if (lines == NULL) {
        return ESP_ERR_NO_MEM;
    }

    err = grbl_web_wait_response(lines);
    cJSON_Delete(lines);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "GRBL unlock failed: %s", esp_err_to_name(err));
        return err;
    }

    /* Give the controller a short idle interval before the next query. */
    vTaskDelay(pdMS_TO_TICKS(GRBL_WEB_UNLOCK_SETTLE_MS));
    xQueueReset(s_response_queue);

    return ESP_OK;
}

/* ---------------------------------------------------------
 * HTTP: GRBL JavaScript resource
 *
 * GET /js/grbl.js
 * --------------------------------------------------------- */

static esp_err_t grbl_web_js_handler(httpd_req_t *req)
{
    FILE *file = fopen("/littlefs/js/grbl.js", "rb");

    if (file == NULL) {
        ESP_LOGE(TAG, "Cannot open /littlefs/js/grbl.js");
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "File not found");
        return ESP_FAIL;
    }

    httpd_resp_set_type(req, "application/javascript; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");

    char buffer[512];
    size_t bytes;
    esp_err_t err = ESP_OK;

    while ((bytes = fread(buffer, 1, sizeof(buffer), file)) > 0) {
        if (httpd_resp_send_chunk(req, buffer, bytes) != ESP_OK) {
            err = ESP_FAIL;
            break;
        }
    }

    fclose(file);

    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, NULL, 0);
    }

    return err;
}

/* ---------------------------------------------------------
 * HTTP: Connect
 *
 * POST /api/grbl/connect
 * --------------------------------------------------------- */


static esp_err_t grbl_web_connect_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "POST /api/grbl/connect");

    /* Consume the small JSON body sent by the common browser POST helper. */
    if (req->content_len > 0) {
        char discard[16];
        size_t received = 0;

        if (req->content_len >= sizeof(discard)) {
            return grbl_web_send_error(req, "400 Bad Request", "invalid_request_size");
        }

        while (received < req->content_len) {
            int ret = httpd_req_recv(req, discard + received,
                                     req->content_len - received);
            if (ret <= 0) return ESP_FAIL;
            received += (size_t)ret;
        }
    }

    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_FAIL;
    }

    if (s_connected) {
        xSemaphoreGive(s_mutex);
        return grbl_web_send_error(req, "409 Conflict", "already_connected");
    }

    esp_err_t err = grbl_open(GRBL_OWNER_WEB_SETTINGS, 0);
    if (err != ESP_OK) {
        xSemaphoreGive(s_mutex);
        return grbl_web_send_error(req, "409 Conflict", "busy");
    }

    xQueueReset(s_response_queue);

    err = grbl_set_callback(
        GRBL_OWNER_WEB_SETTINGS,
        grbl_web_rx_callback,
        NULL
    );

    if (err != ESP_OK) {
        grbl_close(GRBL_OWNER_WEB_SETTINGS);
        xSemaphoreGive(s_mutex);
        return grbl_web_send_error(req, "500 Internal Server Error", "callback_error");
    }

    s_next_session_id++;
    if (s_next_session_id == 0) {
        s_next_session_id = 1;
    }
    s_session_id = s_next_session_id;
    s_last_activity = xTaskGetTickCount();
    s_connected = true;

    /*
     * Reset and unlock on every new logical connection.
     * Keep the session even if the controller does not answer:
     * the user may need to correct the UART baudrate.
     */
    esp_err_t init_err = grbl_web_reset_unlock();
    s_last_activity = xTaskGetTickCount();

    char json[128];
    snprintf(json, sizeof(json),
             "{\"status\":\"connected\",\"session\":%lu,\"initialized\":%s}",
             (unsigned long)s_session_id,
             init_err == ESP_OK ? "true" : "false");

    xSemaphoreGive(s_mutex);

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, json);
}

/* ---------------------------------------------------------
 * HTTP: Send command
 *
 * POST /api/grbl/send
 *
 * Request:
 * {
 *     "command": "$$"
 * }
 *
 * Response:
 * {
 *     "status": "ok",
 *     "lines": [
 *         "$0=10",
 *         "$1=25",
 *         "ok"
 *     ]
 * }
 * --------------------------------------------------------- */

static esp_err_t grbl_web_send_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "POST /api/grbl/send");

    /* Request size validation */

    if (req->content_len == 0 ||
        req->content_len >= GRBL_WEB_REQUEST_SIZE) {

        return grbl_web_send_error(
            req,
            "400 Bad Request",
            "invalid_request_size"
        );
    }

    /* Receive request body */

    char body[GRBL_WEB_REQUEST_SIZE];

    size_t received = 0;

    while (received < req->content_len) {

        int ret = httpd_req_recv(
            req,
            body + received,
            req->content_len - received
        );

        if (ret <= 0) {
            ESP_LOGE(TAG, "Failed to receive request body");
            return ESP_FAIL;
        }

        received += (size_t)ret;
    }

    body[received] = '\0';

    /* Parse JSON */

    cJSON *root = cJSON_Parse(body);

    if (root == NULL) {
        return grbl_web_send_error(
            req,
            "400 Bad Request",
            "invalid_json"
        );
    }

    cJSON *command_json = cJSON_GetObjectItemCaseSensitive(
        root,
        "command"
    );

    if (!cJSON_IsString(command_json) ||
        command_json->valuestring == NULL) {

        cJSON_Delete(root);

        return grbl_web_send_error(
            req,
            "400 Bad Request",
            "missing_command"
        );
    }

    const char *command = command_json->valuestring;

    cJSON *session_json = cJSON_GetObjectItemCaseSensitive(root, "session");
    if (!cJSON_IsNumber(session_json) ||
        session_json->valuedouble < 1 ||
        session_json->valuedouble > 4294967295.0 ||
        session_json->valuedouble != (double)(uint32_t)session_json->valuedouble) {
        cJSON_Delete(root);
        return grbl_web_send_error(req, "400 Bad Request", "invalid_session");
    }
    uint32_t request_session = (uint32_t)session_json->valuedouble;

    size_t command_length = strlen(command);

    if (command_length == 0 ||
        command_length > GRBL_WEB_COMMAND_SIZE) {

        cJSON_Delete(root);

        return grbl_web_send_error(
            req,
            "400 Bad Request",
            "invalid_command"
        );
    }

    /* One HTTP request = one GRBL command. */

    if (strchr(command, '\r') != NULL ||
        strchr(command, '\n') != NULL) {

        cJSON_Delete(root);

        return grbl_web_send_error(
            req,
            "400 Bad Request",
            "multiple_commands_not_allowed"
        );
    }

    char command_buffer[GRBL_WEB_COMMAND_SIZE + 2];

    memcpy(command_buffer, command, command_length);

    command_buffer[command_length] = '\n';
    command_buffer[command_length + 1] = '\0';

    cJSON_Delete(root);

    /* Prepare response before sending command. */

    cJSON *response = cJSON_CreateObject();
    cJSON *lines = cJSON_CreateArray();

    if (response == NULL || lines == NULL) {

        cJSON_Delete(response);
        cJSON_Delete(lines);

        return grbl_web_send_error(
            req,
            "500 Internal Server Error",
            "out_of_memory"
        );
    }

    /* Serialize WEB commands and responses. */

    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {

        cJSON_Delete(response);
        cJSON_Delete(lines);

        return ESP_FAIL;
    }

    if (!s_connected || request_session != s_session_id) {

        xSemaphoreGive(s_mutex);

        cJSON_Delete(response);
        cJSON_Delete(lines);

        return grbl_web_send_error(
            req,
            "409 Conflict",
            "disconnected"
        );
    }

    /*
     * Remove any stale response lines before sending
     * the next command.
     */

    s_last_activity = xTaskGetTickCount();
    xQueueReset(s_response_queue);

    esp_err_t send_err = grbl_send(
        GRBL_OWNER_WEB_SETTINGS,
        command_buffer
    );

    esp_err_t result = ESP_FAIL;

    if (send_err == ESP_OK) {
        result = grbl_web_wait_response(lines);
    }

    /* Determine final HTTP/GRBL status. */

    const char *status;

    if (send_err != ESP_OK) {
        status = "send_error";
    }
    else if (result == ESP_OK) {
        status = "ok";
    }
    else if (result == ESP_ERR_TIMEOUT) {
        status = "timeout";
    }
    else if (result == ESP_FAIL) {
        status = "grbl_error";
    }
    else {
        status = "response_error";
    }

    cJSON_AddStringToObject(response, "status", status);
    cJSON_AddItemToObject(response, "lines", lines);

    char *json = cJSON_PrintUnformatted(response);

    cJSON_Delete(response);

    xSemaphoreGive(s_mutex);

    if (json == NULL) {
        return ESP_ERR_NO_MEM;
    }

    httpd_resp_set_type(req, "application/json");

    if (send_err != ESP_OK) {
        httpd_resp_set_status(req, "500 Internal Server Error");
    }
    else if (result == ESP_ERR_TIMEOUT) {
        httpd_resp_set_status(req, "504 Gateway Timeout");
    }

    esp_err_t http_err = httpd_resp_sendstr(req, json);

    free(json);

    return http_err;
}

/* ---------------------------------------------------------
 * HTTP: Disconnect
 *
 * POST /api/grbl/disconnect
 * --------------------------------------------------------- */

static esp_err_t grbl_web_disconnect_handler(httpd_req_t *req)
{
    char body[GRBL_WEB_REQUEST_SIZE];
    if (req->content_len == 0 || req->content_len >= sizeof(body)) {
        return grbl_web_send_error(req, "400 Bad Request", "invalid_request_size");
    }

    size_t received = 0;
    while (received < req->content_len) {
        int ret = httpd_req_recv(req, body + received, req->content_len - received);
        if (ret <= 0) return ESP_FAIL;
        received += (size_t)ret;
    }
    body[received] = '\0';

    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return grbl_web_send_error(req, "400 Bad Request", "invalid_json");
    }

    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {
        cJSON_Delete(root);
        return ESP_FAIL;
    }

    if (!grbl_web_session_matches(root)) {
        xSemaphoreGive(s_mutex);
        cJSON_Delete(root);
        return grbl_web_send_error(req, "409 Conflict", "stale_session");
    }

    cJSON_Delete(root);

    grbl_set_callback(GRBL_OWNER_WEB_SETTINGS, NULL, NULL);
    esp_err_t err = grbl_close(GRBL_OWNER_WEB_SETTINGS);
    if (err != ESP_OK) {
        xSemaphoreGive(s_mutex);
        return grbl_web_send_error(req, "500 Internal Server Error", "close_error");
    }

    s_connected = false;
    s_session_id = 0;
    s_last_activity = 0;
    xQueueReset(s_response_queue);

    xSemaphoreGive(s_mutex);

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"status\":\"disconnected\"}");
}

/* ---------------------------------------------------------
 * HTTP: Session heartbeat
 *
 * POST /api/grbl/heartbeat
 * --------------------------------------------------------- */

static esp_err_t grbl_web_heartbeat_handler(httpd_req_t *req)
{
    char body[GRBL_WEB_REQUEST_SIZE];
    if (req->content_len == 0 || req->content_len >= sizeof(body)) {
        return grbl_web_send_error(req, "400 Bad Request", "invalid_request_size");
    }

    size_t received = 0;
    while (received < req->content_len) {
        int ret = httpd_req_recv(req, body + received, req->content_len - received);
        if (ret <= 0) return ESP_FAIL;
        received += (size_t)ret;
    }
    body[received] = '\0';

    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return grbl_web_send_error(req, "400 Bad Request", "invalid_json");
    }

    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {
        cJSON_Delete(root);
        return ESP_FAIL;
    }

    bool valid = grbl_web_session_matches(root);
    cJSON_Delete(root);

    if (valid) {
        s_last_activity = xTaskGetTickCount();
    }

    xSemaphoreGive(s_mutex);

    if (!valid) {
        return grbl_web_send_error(req, "409 Conflict", "stale_session");
    }

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
}

/* ---------------------------------------------------------
 * HTTP: UART speed
 *
 * GET /api/grbl/speed
 * --------------------------------------------------------- */

static esp_err_t grbl_web_speed_get_handler(httpd_req_t *req)
{
    char json[64];

    snprintf(
        json,
        sizeof(json),
        "{\"baudrate\":%lu}",
        (unsigned long)grbl_get_speed()
    );

    httpd_resp_set_type(req, "application/json");

    return httpd_resp_sendstr(req, json);
}

/* ---------------------------------------------------------
 * HTTP: Apply UART speed
 *
 * POST /api/grbl/speed
 * --------------------------------------------------------- */

static esp_err_t grbl_web_speed_post_handler(httpd_req_t *req)
{
    char body[GRBL_WEB_REQUEST_SIZE];

    if (req->content_len == 0 || req->content_len >= sizeof(body)) {
        return grbl_web_send_error(req, "400 Bad Request", "invalid_request_size");
    }

    size_t received = 0;
    while (received < req->content_len) {
        int ret = httpd_req_recv(req, body + received, req->content_len - received);
        if (ret <= 0) return ESP_FAIL;
        received += (size_t)ret;
    }
    body[received] = '\0';

    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return grbl_web_send_error(req, "400 Bad Request", "invalid_json");
    }

    cJSON *baud_json = cJSON_GetObjectItemCaseSensitive(root, "baudrate");
    cJSON *session_json = cJSON_GetObjectItemCaseSensitive(root, "session");

    if (!cJSON_IsNumber(baud_json) ||
        baud_json->valuedouble < 9600 ||
        baud_json->valuedouble > 250000 ||
        baud_json->valuedouble != (double)(uint32_t)baud_json->valuedouble ||
        !cJSON_IsNumber(session_json) ||
        session_json->valuedouble < 1 ||
        session_json->valuedouble > 4294967295.0 ||
        session_json->valuedouble != (double)(uint32_t)session_json->valuedouble) {
        cJSON_Delete(root);
        return grbl_web_send_error(req, "400 Bad Request", "invalid_parameters");
    }

    uint32_t baudrate = (uint32_t)baud_json->valuedouble;
    uint32_t request_session = (uint32_t)session_json->valuedouble;
    cJSON_Delete(root);

    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) return ESP_FAIL;

    if (!s_connected || request_session != s_session_id) {
        xSemaphoreGive(s_mutex);
        return grbl_web_send_error(req, "409 Conflict", "stale_session");
    }

    s_last_activity = xTaskGetTickCount();
    esp_err_t err = grbl_set_speed_for_owner(GRBL_OWNER_WEB_SETTINGS, baudrate);
    esp_err_t init_err = ESP_FAIL;

    if (err == ESP_OK) {
        /* Reset and unlock using the newly applied UART baudrate. */
        init_err = grbl_web_reset_unlock();
        s_last_activity = xTaskGetTickCount();
    }

    xSemaphoreGive(s_mutex);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to apply UART speed: %s", esp_err_to_name(err));
        return grbl_web_send_error(req, "400 Bad Request", "apply_speed_failed");
    }

    char json[96];
    snprintf(json, sizeof(json),
             "{\"status\":\"ok\",\"baudrate\":%lu,\"initialized\":%s}",
             (unsigned long)grbl_get_speed(),
             init_err == ESP_OK ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, json);
}

/* ---------------------------------------------------------
 * HTTP: Controller options
 *
 * GET  /api/grbl/options
 * POST /api/grbl/options
 * --------------------------------------------------------- */

static esp_err_t grbl_web_options_get_handler(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();

    if (root == NULL) {
        return ESP_ERR_NO_MEM;
    }

    cJSON_AddBoolToObject(
        root,
        "discard_responses",
        grbl_get_discard_responses()
    );

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    if (json == NULL) {
        return ESP_ERR_NO_MEM;
    }

    httpd_resp_set_type(req, "application/json");

    esp_err_t err = httpd_resp_sendstr(req, json);

    free(json);

    return err;
}

static esp_err_t grbl_web_options_post_handler(httpd_req_t *req)
{
    char body[GRBL_WEB_REQUEST_SIZE];

    if (req->content_len == 0 || req->content_len >= sizeof(body)) {
        return grbl_web_send_error(req, "400 Bad Request", "invalid_request_size");
    }

    size_t received = 0;
    while (received < req->content_len) {
        int ret = httpd_req_recv(req, body + received, req->content_len - received);
        if (ret <= 0) return ESP_FAIL;
        received += (size_t)ret;
    }
    body[received] = '\0';

    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return grbl_web_send_error(req, "400 Bad Request", "invalid_json");
    }

    cJSON *discard_json = cJSON_GetObjectItemCaseSensitive(root, "discard_responses");
    cJSON *session_json = cJSON_GetObjectItemCaseSensitive(root, "session");

    if (!cJSON_IsBool(discard_json) ||
        !cJSON_IsNumber(session_json) ||
        session_json->valuedouble < 1 ||
        session_json->valuedouble > 4294967295.0 ||
        session_json->valuedouble != (double)(uint32_t)session_json->valuedouble) {
        cJSON_Delete(root);
        return grbl_web_send_error(req, "400 Bad Request", "invalid_parameters");
    }

    bool enabled = cJSON_IsTrue(discard_json);
    uint32_t request_session = (uint32_t)session_json->valuedouble;
    cJSON_Delete(root);

    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) return ESP_FAIL;

    if (!s_connected || request_session != s_session_id) {
        xSemaphoreGive(s_mutex);
        return grbl_web_send_error(req, "409 Conflict", "stale_session");
    }

    s_last_activity = xTaskGetTickCount();
    esp_err_t err = grbl_set_discard_responses(enabled);
    xSemaphoreGive(s_mutex);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to save controller options: %s", esp_err_to_name(err));
        return grbl_web_send_error(req, "500 Internal Server Error", "save_error");
    }

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(
        req,
        enabled
        ? "{\"status\":\"ok\",\"discard_responses\":true}"
        : "{\"status\":\"ok\",\"discard_responses\":false}"
    );
}


/* Return compile-time machine defaults from components/grbl/grbl.c. */
static esp_err_t grbl_web_defaults_get_handler(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *settings = cJSON_CreateArray();

    if (root == NULL || settings == NULL) {
        cJSON_Delete(root);
        cJSON_Delete(settings);
        return grbl_web_send_error(req, "500 Internal Server Error", "out_of_memory");
    }

    for (size_t i = 0; i < GRBL_SETTINGS_COUNT; i++) {
        uint16_t id;
        float value;

        if (grbl_get_setting_default_by_index(i, &id, &value) != ESP_OK) {
            cJSON_Delete(root);
            cJSON_Delete(settings);
            return grbl_web_send_error(req, "500 Internal Server Error", "defaults_read_error");
        }

        cJSON *item = cJSON_CreateObject();
        if (item == NULL) {
            cJSON_Delete(root);
            cJSON_Delete(settings);
            return grbl_web_send_error(req, "500 Internal Server Error", "out_of_memory");
        }

        cJSON_AddNumberToObject(item, "id", id);
        cJSON_AddNumberToObject(item, "value", value);
        cJSON_AddItemToArray(settings, item);
    }

    cJSON_AddItemToObject(root, "settings", settings);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    if (json == NULL) {
        return grbl_web_send_error(req, "500 Internal Server Error", "out_of_memory");
    }

    httpd_resp_set_type(req, "application/json");
    esp_err_t err = httpd_resp_sendstr(req, json);
    free(json);
    return err;
}

/* Two GRBL settings banks stored in NVS. Legacy "settings" migrates to bank1. */
static esp_err_t grbl_web_archive_get_handler(httpd_req_t *req)
{
    char query[32] = {0};
    char bank_text[8] = {0};
    uint8_t bank = 1;
    const char *key;
    nvs_handle_t handle;
    esp_err_t err;
    size_t size = 0;
    char *json;

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "bank", bank_text, sizeof(bank_text)) == ESP_OK) {
        int parsed = atoi(bank_text);
        if (parsed != 1 && parsed != 2) {
            return grbl_web_send_error(req, "400 Bad Request", "invalid_bank");
        }
        bank = (uint8_t)parsed;
    }

    key = (bank == 1) ? "bank1" : "bank2";
    err = nvs_open("grblarc", NVS_READONLY, &handle);
    if (err != ESP_OK) {
        httpd_resp_set_status(req, "404 Not Found");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"status\":\"archive_empty\"}");
    }

    err = nvs_get_str(handle, key, NULL, &size);

    /* Preserve the old single archive as bank 1 on first access after upgrade. */
    if ((err == ESP_ERR_NVS_NOT_FOUND || err != ESP_OK) && bank == 1) {
        size = 0;
        err = nvs_get_str(handle, "settings", NULL, &size);
        if (err == ESP_OK && size > 0 && size <= GRBL_WEB_REQUEST_SIZE) {
            json = malloc(size);
            if (json == NULL) {
                nvs_close(handle);
                return grbl_web_send_error(req, "500 Internal Server Error", "out_of_memory");
            }
            err = nvs_get_str(handle, "settings", json, &size);
            nvs_close(handle);
            if (err != ESP_OK) {
                free(json);
                return grbl_web_send_error(req, "500 Internal Server Error", "archive_read_error");
            }

            nvs_handle_t write_handle;
            if (nvs_open("grblarc", NVS_READWRITE, &write_handle) == ESP_OK) {
                esp_err_t save_err = nvs_set_str(write_handle, "bank1", json);
                if (save_err == ESP_OK) save_err = nvs_commit(write_handle);
                nvs_close(write_handle);
                if (save_err != ESP_OK) {
                    free(json);
                    return grbl_web_send_error(req, "500 Internal Server Error", "archive_migration_error");
                }
            }

            cJSON *legacy_root = cJSON_Parse(json);
            cJSON *legacy_settings = legacy_root
                ? cJSON_GetObjectItemCaseSensitive(legacy_root, "settings") : NULL;
            cJSON *item = NULL;
            cJSON_ArrayForEach(item, legacy_settings) {
                cJSON *id = cJSON_GetObjectItemCaseSensitive(item, "id");
                cJSON *value = cJSON_GetObjectItemCaseSensitive(item, "value");
                if (cJSON_IsNumber(id) && cJSON_IsNumber(value) &&
                    id->valuedouble >= 0 && id->valuedouble <= 65535 &&
                    id->valuedouble == (double)(uint16_t)id->valuedouble &&
                    isfinite(value->valuedouble)) {
                    (void)grbl_set_setting_bank(1, (uint16_t)id->valuedouble,
                                                 (float)value->valuedouble);
                }
            }
            cJSON_Delete(legacy_root);
            httpd_resp_set_type(req, "application/json");
            err = httpd_resp_sendstr(req, json);
            free(json);
            return err;
        }
    }

    if (err != ESP_OK || size == 0 || size > GRBL_WEB_REQUEST_SIZE) {
        nvs_close(handle);
        httpd_resp_set_status(req, "404 Not Found");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"status\":\"archive_empty\"}");
    }

    json = malloc(size);
    if (json == NULL) {
        nvs_close(handle);
        return grbl_web_send_error(req, "500 Internal Server Error", "out_of_memory");
    }
    err = nvs_get_str(handle, key, json, &size);
    nvs_close(handle);
    if (err != ESP_OK) {
        free(json);
        return grbl_web_send_error(req, "500 Internal Server Error", "archive_read_error");
    }

    /* Keep the GRBL Manager's in-memory two-column table in sync with NVS. */
    cJSON *root = cJSON_Parse(json);
    cJSON *settings = root ? cJSON_GetObjectItemCaseSensitive(root, "settings") : NULL;
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, settings) {
        cJSON *id = cJSON_GetObjectItemCaseSensitive(item, "id");
        cJSON *value = cJSON_GetObjectItemCaseSensitive(item, "value");
        if (cJSON_IsNumber(id) && cJSON_IsNumber(value) &&
            id->valuedouble >= 0 && id->valuedouble <= 65535 &&
            id->valuedouble == (double)(uint16_t)id->valuedouble &&
            isfinite(value->valuedouble)) {
            (void)grbl_set_setting_bank(bank, (uint16_t)id->valuedouble,
                                         (float)value->valuedouble);
        }
    }
    cJSON_Delete(root);

    httpd_resp_set_type(req, "application/json");
    err = httpd_resp_sendstr(req, json);
    free(json);
    return err;
}

static esp_err_t grbl_web_archive_post_handler(httpd_req_t *req)
{
    if (req->content_len == 0 || req->content_len >= GRBL_WEB_REQUEST_SIZE)
        return grbl_web_send_error(req, "400 Bad Request", "invalid_request_size");

    char body[GRBL_WEB_REQUEST_SIZE];
    size_t received = 0;
    while (received < req->content_len) {
        int ret = httpd_req_recv(req, body + received, req->content_len - received);
        if (ret <= 0) return ESP_FAIL;
        received += (size_t)ret;
    }
    body[received] = '\0';

    cJSON *root = cJSON_Parse(body);
    cJSON *bank_item = root ? cJSON_GetObjectItemCaseSensitive(root, "bank") : NULL;
    cJSON *settings = root ? cJSON_GetObjectItemCaseSensitive(root, "settings") : NULL;
    uint8_t bank = 1;

    if (bank_item != NULL) {
        if (!cJSON_IsNumber(bank_item) ||
            (bank_item->valuedouble != 1.0 && bank_item->valuedouble != 2.0)) {
            cJSON_Delete(root);
            return grbl_web_send_error(req, "400 Bad Request", "invalid_bank");
        }
        bank = (uint8_t)bank_item->valueint;
    }

    if (!cJSON_IsArray(settings) || cJSON_GetArraySize(settings) == 0) {
        cJSON_Delete(root);
        return grbl_web_send_error(req, "400 Bad Request", "invalid_settings");
    }

    cJSON *item = NULL;
    cJSON_ArrayForEach(item, settings) {
        cJSON *id = cJSON_GetObjectItemCaseSensitive(item, "id");
        cJSON *value = cJSON_GetObjectItemCaseSensitive(item, "value");
        if (!cJSON_IsNumber(id) || id->valuedouble < 0 || id->valuedouble > 65535 ||
            id->valuedouble != (double)(uint16_t)id->valuedouble ||
            !cJSON_IsNumber(value) || !isfinite(value->valuedouble) ||
            grbl_get_setting_bank(bank, (uint16_t)id->valuedouble, &(float){0}) == ESP_ERR_NOT_FOUND) {
            cJSON_Delete(root);
            return grbl_web_send_error(req, "400 Bad Request", "invalid_setting");
        }
    }

    char *json = cJSON_PrintUnformatted(root);
    if (json == NULL) {
        cJSON_Delete(root);
        return grbl_web_send_error(req, "500 Internal Server Error", "out_of_memory");
    }
    cJSON_Delete(root);

    if (strlen(json) + 1 > GRBL_WEB_REQUEST_SIZE) {
        free(json);
        return grbl_web_send_error(req, "413 Payload Too Large", "archive_too_large");
    }

    const char *key = (bank == 1) ? "bank1" : "bank2";
    nvs_handle_t handle;
    esp_err_t err = nvs_open("grblarc", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_str(handle, key, json);
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    if (err != ESP_OK) {
        free(json);
        return grbl_web_send_error(req, "500 Internal Server Error", "archive_save_error");
    }

    /* Update the corresponding column in the GRBL Manager array. */
    cJSON *saved_root = cJSON_Parse(json);
    cJSON *saved_settings = saved_root
        ? cJSON_GetObjectItemCaseSensitive(saved_root, "settings") : NULL;
    cJSON_ArrayForEach(item, saved_settings) {
        cJSON *id = cJSON_GetObjectItemCaseSensitive(item, "id");
        cJSON *value = cJSON_GetObjectItemCaseSensitive(item, "value");
        if (cJSON_IsNumber(id) && cJSON_IsNumber(value)) {
            (void)grbl_set_setting_bank(bank, (uint16_t)id->valuedouble,
                                         (float)value->valuedouble);
        }
    }
    cJSON_Delete(saved_root);
    free(json);

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
}

/* ---------------------------------------------------------
 * Physical GRBL controller status
 * --------------------------------------------------------- */

static const char *grbl_web_owner_name(grbl_owner_t owner)
{
    switch (owner) {
    case GRBL_OWNER_WEB_SETTINGS: return "WEB / GRBL";
    case GRBL_OWNER_WEB_CONSOLE:  return "WEB / Консоль";
    case GRBL_OWNER_WEB_MACROS:   return "WEB / Макроси";
    case GRBL_OWNER_TCP_9100:     return "TCP 9100 / HPGL";
    case GRBL_OWNER_TCP_9101:     return "TCP 9101 / GRBL";
    default:                      return "Вільний";
    }
}

static esp_err_t grbl_web_device_status_handler(httpd_req_t *req)
{
    grbl_owner_t owner = grbl_get_owner();
    bool busy = owner != GRBL_OWNER_NONE;
    bool connected = grbl_is_connected() || busy;

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) return ESP_ERR_NO_MEM;

    cJSON_AddBoolToObject(root, "connected", connected);
    cJSON_AddStringToObject(root, "version", grbl_get_firmware_version());
    cJSON_AddBoolToObject(root, "busy", busy);
    cJSON_AddStringToObject(root, "owner", grbl_web_owner_name(owner));

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == NULL) return ESP_ERR_NO_MEM;

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t result = httpd_resp_sendstr(req, json);
    free(json);
    return result;
}

/* ---------------------------------------------------------
 * HTTP handlers registration
 * --------------------------------------------------------- */

esp_err_t grbl_web_register_http_handlers(httpd_handle_t server)
{
    ESP_LOGI(TAG, "Registering GRBL Web HTTP handlers");

    if (server == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (s_mutex != NULL || s_response_queue != NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    httpd_uri_t device_status_uri = {
        .uri = "/api/grbl/device-status", .method = HTTP_GET,
        .handler = grbl_web_device_status_handler, .user_ctx = NULL
    };
    esp_err_t err = httpd_register_uri_handler(server, &device_status_uri);
    if (err != ESP_OK) return err;

    /* Create response queue. */

    s_response_queue = xQueueCreate(
        GRBL_WEB_RESPONSE_QUEUE_SIZE,
        sizeof(grbl_web_response_t)
    );

    if (s_response_queue == NULL) {

        ESP_LOGE(TAG, "Failed to create response queue");

        return ESP_ERR_NO_MEM;
    }

    /* Create WEB mutex. */

    s_mutex = xSemaphoreCreateMutex();

    if (s_mutex == NULL) {

        vQueueDelete(s_response_queue);
        s_response_queue = NULL;

        ESP_LOGE(TAG, "Failed to create mutex");

        return ESP_ERR_NO_MEM;
    }

    err = ESP_FAIL;

    /* Start session watchdog. */
    if (xTaskCreate(
            grbl_web_watchdog_task,
            "grbl_web_watchdog",
            3072,
            NULL,
            5,
            &s_watchdog_task
        ) != pdPASS) {
        ESP_LOGE(TAG, "Failed to create WEB session watchdog");
        goto registration_error;
    }

    /* Connect handler. */

    httpd_uri_t connect_uri = {
        .uri = "/api/grbl/connect",
        .method = HTTP_POST,
        .handler = grbl_web_connect_handler,
        .user_ctx = NULL
    };

    err = httpd_register_uri_handler(
        server,
        &connect_uri
    );

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Connect handler registration failed");
        goto registration_error;
    }

    /* Send handler. */

    httpd_uri_t send_uri = {
        .uri = "/api/grbl/send",
        .method = HTTP_POST,
        .handler = grbl_web_send_handler,
        .user_ctx = NULL
    };

    err = httpd_register_uri_handler(
        server,
        &send_uri
    );

httpd_uri_t js_uri = {
    .uri = "/js/grbl.js",
    .method = HTTP_GET,
    .handler = grbl_web_js_handler,
    .user_ctx = NULL
    };

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "GRBL JS handler registration failed");
        goto registration_error;
    }

    err = httpd_register_uri_handler(server, &js_uri);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Send handler registration failed");

        httpd_unregister_uri_handler(
            server,
            connect_uri.uri,
            connect_uri.method
        );

        goto registration_error;
    }

    /* Heartbeat handler. */
    httpd_uri_t heartbeat_uri = {
        .uri = "/api/grbl/heartbeat",
        .method = HTTP_POST,
        .handler = grbl_web_heartbeat_handler,
        .user_ctx = NULL
    };

    err = httpd_register_uri_handler(server, &heartbeat_uri);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Heartbeat handler registration failed");
        goto registration_error;
    }

    /* Disconnect handler. */

    httpd_uri_t disconnect_uri = {
        .uri = "/api/grbl/disconnect",
        .method = HTTP_POST,
        .handler = grbl_web_disconnect_handler,
        .user_ctx = NULL
    };

    err = httpd_register_uri_handler(
        server,
        &disconnect_uri
    );

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Disconnect handler registration failed");

        httpd_unregister_uri_handler(
            server,
            connect_uri.uri,
            connect_uri.method
        );

        httpd_unregister_uri_handler(
            server,
            send_uri.uri,
            send_uri.method
        );

        goto registration_error;
    }

    /* UART speed: GET saved value. */
    httpd_uri_t speed_get_uri = {
        .uri = "/api/grbl/speed",
        .method = HTTP_GET,
        .handler = grbl_web_speed_get_handler,
        .user_ctx = NULL
    };

    err = httpd_register_uri_handler(server, &speed_get_uri);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Speed GET handler registration failed");
        goto registration_error;
    }

    /* UART speed: POST apply while owning the manager. */
    httpd_uri_t speed_post_uri = {
        .uri = "/api/grbl/speed",
        .method = HTTP_POST,
        .handler = grbl_web_speed_post_handler,
        .user_ctx = NULL
    };

    err = httpd_register_uri_handler(server, &speed_post_uri);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Speed POST handler registration failed");
        goto registration_error;
    }

    /* Controller options: GET */

    httpd_uri_t options_get_uri = {
        .uri = "/api/grbl/options",
        .method = HTTP_GET,
        .handler = grbl_web_options_get_handler,
        .user_ctx = NULL
    };

    err = httpd_register_uri_handler(server, &options_get_uri);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Options GET handler registration failed");
        goto registration_error;
    }

    /* Controller options: POST */

    httpd_uri_t options_post_uri = {
        .uri = "/api/grbl/options",
        .method = HTTP_POST,
        .handler = grbl_web_options_post_handler,
        .user_ctx = NULL
    };

    err = httpd_register_uri_handler(server, &options_post_uri);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Options POST handler registration failed");

        httpd_unregister_uri_handler(
            server,
            options_get_uri.uri,
            options_get_uri.method
        );

        goto registration_error;
    }


    httpd_uri_t defaults_get_uri = {
        .uri = "/api/grbl/defaults", .method = HTTP_GET,
        .handler = grbl_web_defaults_get_handler, .user_ctx = NULL
    };
    err = httpd_register_uri_handler(server, &defaults_get_uri);
    if (err != ESP_OK) goto registration_error;

    httpd_uri_t archive_get_uri = {
        .uri = "/api/grbl/archive", .method = HTTP_GET,
        .handler = grbl_web_archive_get_handler, .user_ctx = NULL
    };
    err = httpd_register_uri_handler(server, &archive_get_uri);
    if (err != ESP_OK) goto registration_error;

    httpd_uri_t archive_post_uri = {
        .uri = "/api/grbl/archive", .method = HTTP_POST,
        .handler = grbl_web_archive_post_handler, .user_ctx = NULL
    };
    err = httpd_register_uri_handler(server, &archive_post_uri);
    if (err != ESP_OK) goto registration_error;

    ESP_LOGI(TAG, "GRBL Web HTTP handlers registered");

    return ESP_OK;

registration_error:

    if (s_watchdog_task != NULL) {
        vTaskDelete(s_watchdog_task);
        s_watchdog_task = NULL;
    }

    vSemaphoreDelete(s_mutex);
    s_mutex = NULL;

    vQueueDelete(s_response_queue);
    s_response_queue = NULL;

    return err;
}
