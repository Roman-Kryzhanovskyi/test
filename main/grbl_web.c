
/* grbl_web.c - GRBL Web interface */

#include <stdio.h>
#include <stdbool.h>
#include <string.h>

#include "grbl_web.h"
#include "grbl.h"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include "esp_log.h"

#define GRBL_WEB_EVENT_QUEUE_SIZE  16
#define GRBL_WEB_LINE_SIZE         256

static const char *TAG = "GRBL_WEB";

/* ---------------------------------------------------------
 * Private data
 * --------------------------------------------------------- */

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
 * HTTP: Connect to GRBL
 * --------------------------------------------------------- */

static esp_err_t grbl_web_connect_handler(httpd_req_t *req)
{
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_FAIL;
    }

    if (s_connected) {
        xSemaphoreGive(s_mutex);

        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(
            req,
            "{\"status\":\"already_connected\"}"
        );
    }

    esp_err_t err = grbl_open(GRBL_OWNER_WEB, 0);

    if (err != ESP_OK) {
        xSemaphoreGive(s_mutex);

        httpd_resp_set_status(req, "409 Conflict");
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

    if (err == ESP_OK) {
        s_connected = true;
        err = grbl_send(GRBL_OWNER_WEB, "$I\n");
    }

    if (err != ESP_OK) {
        s_connected = false;
        grbl_close(GRBL_OWNER_WEB);

        xSemaphoreGive(s_mutex);

        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(
            req,
            "{\"status\":\"communication_error\"}"
        );
    }

    xSemaphoreGive(s_mutex);

    httpd_resp_set_type(req, "application/json");

    return httpd_resp_sendstr(
        req,
        "{\"status\":\"connected\"}"
    );
}

/* ---------------------------------------------------------
 * HTTP: Get GRBL events
 * --------------------------------------------------------- */

static esp_err_t grbl_web_events_handler(httpd_req_t *req)
{
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_FAIL;
    }

    if (!s_connected) {
        xSemaphoreGive(s_mutex);

        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(
            req,
            "{\"status\":\"disconnected\"}"
        );
    }

    xSemaphoreGive(s_mutex);

    grbl_web_event_t event;

    char response[
        GRBL_WEB_EVENT_QUEUE_SIZE *
        (GRBL_WEB_LINE_SIZE + 8) + 32
    ];

    char escaped[GRBL_WEB_LINE_SIZE * 2];

    size_t offset = 0;

    offset += snprintf(
        response + offset,
        sizeof(response) - offset,
        "{\"events\":["
    );

    bool first = true;

    while (xQueueReceive(s_event_queue, &event, 0) == pdTRUE) {
        grbl_web_json_escape(
            escaped,
            sizeof(escaped),
            event.line
        );

        int written = snprintf(
            response + offset,
            sizeof(response) - offset,
            "%s\"%s\"",
            first ? "" : ",",
            escaped
        );

        if (written < 0 ||
            (size_t)written >= sizeof(response) - offset) {
            break;
        }

        offset += written;
        first = false;
    }

    snprintf(
        response + offset,
        sizeof(response) - offset,
        "]}"
    );

    httpd_resp_set_type(req, "application/json");

    return httpd_resp_sendstr(req, response);
}

/* ---------------------------------------------------------
 * HTTP: Disconnect from GRBL
 * --------------------------------------------------------- */

static esp_err_t grbl_web_disconnect_handler(httpd_req_t *req)
{
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_FAIL;
    }

    if (!s_connected) {
        xSemaphoreGive(s_mutex);

        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(
            req,
            "{\"status\":\"disconnected\"}"
        );
    }

    esp_err_t err = grbl_close(GRBL_OWNER_WEB);

    if (err != ESP_OK) {
        xSemaphoreGive(s_mutex);

        httpd_resp_set_status(req, "500 Internal Server Error");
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
        .uri      = "/api/grbl/connect",
        .method   = HTTP_POST,
        .handler  = grbl_web_connect_handler,
        .user_ctx = NULL
    };

    esp_err_t err = httpd_register_uri_handler(
        server,
        &connect_uri
    );

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register connect handler: %s",
                 esp_err_to_name(err));
        return err;
    }

    httpd_uri_t events_uri = {
        .uri      = "/api/grbl/events",
        .method   = HTTP_GET,
        .handler  = grbl_web_events_handler,
        .user_ctx = NULL
    };

    err = httpd_register_uri_handler(server, &events_uri);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register events handler: %s",
                 esp_err_to_name(err));
        return err;
    }

    httpd_uri_t disconnect_uri = {
        .uri      = "/api/grbl/disconnect",
        .method   = HTTP_POST,
        .handler  = grbl_web_disconnect_handler,
        .user_ctx = NULL
    };

    err = httpd_register_uri_handler(server, &disconnect_uri);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register disconnect handler: %s",
                 esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "GRBL Web HTTP handlers registered");

    return ESP_OK;
}
