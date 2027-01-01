
/* grbl_web.c - GRBL Web interface */

#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>

#include "grbl_web.h"
#include "grbl.h"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include "esp_log.h"
#include "cJSON.h"

/* ---------------------------------------------------------
 * Configuration
 * --------------------------------------------------------- */

#define GRBL_WEB_EVENT_QUEUE_SIZE  64   // максимальна кількість подій у черзі
#define GRBL_WEB_LINE_SIZE         256  // максимальна довжина рядка події GRBL
#define GRBL_WEB_COMMAND_SIZE      128  // максимальна довжина команди GRBL
#define GRBL_WEB_REQUEST_SIZE      256  // максимальна довжина запиту GRBL

/* ---------------------------------------------------------
 * Private data
 * --------------------------------------------------------- */

static const char *TAG = "GRBL_WEB";

typedef struct {
    char line[GRBL_WEB_LINE_SIZE];
} grbl_web_event_t;

static QueueHandle_t s_event_queue = NULL;
static SemaphoreHandle_t s_mutex = NULL;
static bool s_connected = false;

/* ---------------------------------------------------------
 * JSON escape
 * --------------------------------------------------------- */

static size_t grbl_web_json_escape(
    char *dest,
    size_t dest_size,
    const char *src)
{
    size_t pos = 0;

    while (*src && pos + 1 < dest_size) {
        unsigned char ch = (unsigned char)*src;

        if (ch == '"' || ch == '\\') {
            if (pos + 2 >= dest_size) {
                break;
            }

            dest[pos++] = '\\';
            dest[pos++] = (char)ch;
        }
        else if (ch < 0x20) {
            dest[pos++] = ' ';
        }
        else {
            dest[pos++] = (char)ch;
        }

        src++;
    }

    dest[pos] = '\0';

    return pos;
}

/* ---------------------------------------------------------
 * GRBL RX callback
 * --------------------------------------------------------- */

static void grbl_web_rx_callback(const char *line, void *context)
{
    (void)context;

    if (line == NULL || s_event_queue == NULL) {
        return;
    }

    grbl_web_event_t event = {0};

    strncpy(event.line, line, sizeof(event.line) - 1);

    if (xQueueSend(s_event_queue, &event, 0) != pdTRUE) {
        ESP_LOGW(TAG, "GRBL event queue is full");
    }
}

/* ---------------------------------------------------------
 * HTTP: Connect
 * --------------------------------------------------------- */

static esp_err_t grbl_web_connect_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "POST /api/grbl/connect");

    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_FAIL;
    }

    if (s_connected) {
        xSemaphoreGive(s_mutex);

        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");

        return httpd_resp_sendstr(
            req,
            "{\"status\":\"already_connected\"}"
        );
    }

    esp_err_t err = grbl_open(GRBL_OWNER_WEB, 0);

    if (err != ESP_OK) {
        xSemaphoreGive(s_mutex);

        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");

        return httpd_resp_sendstr(
            req,
            "{\"status\":\"busy\"}"
        );
    }

    xQueueReset(s_event_queue);

    err = grbl_set_callback(
        GRBL_OWNER_WEB,
        grbl_web_rx_callback,
        NULL
    );

    if (err != ESP_OK) {
        grbl_close(GRBL_OWNER_WEB);
        xSemaphoreGive(s_mutex);

        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");

        ESP_LOGE(TAG, "Callback registration failed: %s",
                 esp_err_to_name(err));

        return httpd_resp_sendstr(
            req,
            "{\"status\":\"callback_error\"}"
        );
    }

    s_connected = true;

    xSemaphoreGive(s_mutex);

    httpd_resp_set_type(req, "application/json");

    return httpd_resp_sendstr(
        req,
        "{\"status\":\"connected\"}"
    );
}

/* ---------------------------------------------------------
 * HTTP: Send command
 *
 * Request:
 * POST /api/grbl/send
 *
 * JSON:
 * {"command":"$$"}
 * --------------------------------------------------------- */

static esp_err_t grbl_web_send_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "POST /api/grbl/send");

    if (req->content_len == 0 ||
        req->content_len >= GRBL_WEB_REQUEST_SIZE) {

        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");

        return httpd_resp_sendstr(
            req,
            "{\"status\":\"invalid_request_size\"}"
        );
    }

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

    cJSON *root = cJSON_Parse(body);

    if (root == NULL) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");

        return httpd_resp_sendstr(
            req,
            "{\"status\":\"invalid_json\"}"
        );
    }

    cJSON *command_json = cJSON_GetObjectItemCaseSensitive(
        root,
        "command"
    );

    if (!cJSON_IsString(command_json) ||
        command_json->valuestring == NULL) {

        cJSON_Delete(root);

        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");

        return httpd_resp_sendstr(
            req,
            "{\"status\":\"missing_command\"}"
        );
    }

    const char *command = command_json->valuestring;
    size_t command_length = strlen(command);

    if (command_length == 0 ||
        command_length > GRBL_WEB_COMMAND_SIZE) {

        cJSON_Delete(root);

        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");

        return httpd_resp_sendstr(
            req,
            "{\"status\":\"invalid_command\"}"
        );
    }

    /* One HTTP request = one GRBL command. */

    if (strchr(command, '\r') != NULL ||
        strchr(command, '\n') != NULL) {

        cJSON_Delete(root);

        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");

        return httpd_resp_sendstr(
            req,
            "{\"status\":\"multiple_commands_not_allowed\"}"
        );
    }

    char command_buffer[GRBL_WEB_COMMAND_SIZE + 2];

    memcpy(command_buffer, command, command_length);
    command_buffer[command_length] = '\n';
    command_buffer[command_length + 1] = '\0';

    cJSON_Delete(root);

    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_FAIL;
    }

    if (!s_connected) {
        xSemaphoreGive(s_mutex);

        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");

        return httpd_resp_sendstr(
            req,
            "{\"status\":\"disconnected\"}"
        );
    }

    esp_err_t err = grbl_send(
        GRBL_OWNER_WEB,
        command_buffer
    );

    xSemaphoreGive(s_mutex);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "GRBL command send failed: %s",
                 esp_err_to_name(err));

        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");

        return httpd_resp_sendstr(
            req,
            "{\"status\":\"send_error\"}"
        );
    }

    httpd_resp_set_type(req, "application/json");

    return httpd_resp_sendstr(
        req,
        "{\"status\":\"sent\"}"
    );
}

/* ---------------------------------------------------------
 * HTTP: Get events
 * --------------------------------------------------------- */


static esp_err_t grbl_web_events_handler(httpd_req_t *req)
{
    ESP_LOGD(TAG, "GET /api/grbl/events");

    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_FAIL;
    }

    if (!s_connected) {
        xSemaphoreGive(s_mutex);

        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");

        return httpd_resp_sendstr(req, "{\"status\":\"disconnected\"}");
    }

    xSemaphoreGive(s_mutex);

    const size_t response_size =
        GRBL_WEB_EVENT_QUEUE_SIZE *
        (GRBL_WEB_LINE_SIZE + 8) + 32;

    char *response = malloc(response_size);
    char *escaped = malloc(GRBL_WEB_LINE_SIZE * 2);

    if (response == NULL || escaped == NULL) {
        free(response);
        free(escaped);

        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");

        return httpd_resp_sendstr(req, "{\"status\":\"out_of_memory\"}");
    }

    grbl_web_event_t event;
    size_t offset = 0;

    offset += snprintf(
        response + offset,
        response_size - offset,
        "{\"events\":["
    );

    bool first = true;

    while (xQueueReceive(s_event_queue, &event, 0) == pdTRUE) {

        grbl_web_json_escape(
            escaped,
            GRBL_WEB_LINE_SIZE * 2,
            event.line
        );

        int written = snprintf(
            response + offset,
            response_size - offset,
            "%s\"%s\"",
            first ? "" : ",",
            escaped
        );

        if (written < 0 ||
            (size_t)written >= response_size - offset) {
            break;
        }

        offset += (size_t)written;
        first = false;
    }

    snprintf(
        response + offset,
        response_size - offset,
        "]}"
    );

    httpd_resp_set_type(req, "application/json");

    esp_err_t err = httpd_resp_sendstr(req, response);

    free(escaped);
    free(response);

    return err;
}

/* ---------------------------------------------------------
 * HTTP: Disconnect
 * --------------------------------------------------------- */

static esp_err_t grbl_web_disconnect_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "POST /api/grbl/disconnect");

    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_FAIL;
    }

    if (!s_connected) {
        xSemaphoreGive(s_mutex);

        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");

        return httpd_resp_sendstr(
            req,
            "{\"status\":\"disconnected\"}"
        );
    }

    esp_err_t err = grbl_close(GRBL_OWNER_WEB);

    if (err != ESP_OK) {
        xSemaphoreGive(s_mutex);

        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");

        return httpd_resp_sendstr(
            req,
            "{\"status\":\"error\"}"
        );
    }

    s_connected = false;

    xQueueReset(s_event_queue);

    xSemaphoreGive(s_mutex);

    httpd_resp_set_type(req, "application/json");

    return httpd_resp_sendstr(
        req,
        "{\"status\":\"disconnected\"}"
    );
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

    s_event_queue = xQueueCreate(
        GRBL_WEB_EVENT_QUEUE_SIZE,
        sizeof(grbl_web_event_t)
    );

    if (s_event_queue == NULL) {
        ESP_LOGE(TAG, "Failed to create event queue");
        return ESP_ERR_NO_MEM;
    }

    s_mutex = xSemaphoreCreateMutex();

    if (s_mutex == NULL) {
        vQueueDelete(s_event_queue);
        s_event_queue = NULL;

        ESP_LOGE(TAG, "Failed to create mutex");
        return ESP_ERR_NO_MEM;
    }

    httpd_uri_t connect_uri = {
        .uri = "/api/grbl/connect",
        .method = HTTP_POST,
        .handler = grbl_web_connect_handler,
        .user_ctx = NULL
    };

    esp_err_t err = httpd_register_uri_handler(server, &connect_uri);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Connect handler registration failed: %s",
                 esp_err_to_name(err));
        return err;
    }

    httpd_uri_t send_uri = {
        .uri = "/api/grbl/send",
        .method = HTTP_POST,
        .handler = grbl_web_send_handler,
        .user_ctx = NULL
    };

    err = httpd_register_uri_handler(server, &send_uri);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Send handler registration failed: %s",
                 esp_err_to_name(err));
        return err;
    }

    httpd_uri_t events_uri = {
        .uri = "/api/grbl/events",
        .method = HTTP_GET,
        .handler = grbl_web_events_handler,
        .user_ctx = NULL
    };

    err = httpd_register_uri_handler(server, &events_uri);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Events handler registration failed: %s",
                 esp_err_to_name(err));
        return err;
    }

    httpd_uri_t disconnect_uri = {
        .uri = "/api/grbl/disconnect",
        .method = HTTP_POST,
        .handler = grbl_web_disconnect_handler,
        .user_ctx = NULL
    };

    err = httpd_register_uri_handler(server, &disconnect_uri);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Disconnect handler registration failed: %s",
                 esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "GRBL Web HTTP handlers registered");

    return ESP_OK;
}
