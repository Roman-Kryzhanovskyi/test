#include "printer_upnp.h"
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "wifi_manager.h"

static const char *TAG = "UPNP";
/* ============ UPnP / SSDP Discovery =========================== */
#if UPNP_ENABLE

static char s_rx_buffer[RX_BUFFER_SIZE];
static volatile bool s_started = false;
static volatile bool s_stop_requested = false;
static TaskHandle_t s_task_handle = NULL;
static volatile int s_ssdp_socket = -1;
static SemaphoreHandle_t s_start_sem;
static esp_err_t s_start_result = ESP_FAIL;
static int s_job_id = 0;
static bool s_job_active = false;
static uint32_t s_job_bytes = 0;

static void signal_start_result(esp_err_t result)
{
    s_start_result = result;
    if (s_start_sem) xSemaphoreGive(s_start_sem);
}

/* Усі SSDP-представлення нашого пристрою */
static const char *const ssdp_targets[] = {
    "upnp:rootdevice",
    UPNP_UUID,
    UPNP_DEVICE_TYPE,
    UPNP_PRINT_SERVICE_TYPE
};

/* ---------------------------------------------------------------
 * Допоміжні функції
 * ------------------------------------------------------------- */

static void ipv4_to_string(uint32_t network_order_ip,
                           char *out, size_t out_size)
{
    const uint32_t ip = ntohl(network_order_ip);

    snprintf(out, out_size, "%u.%u.%u.%u",
             (unsigned)((ip >> 24) & 0xFFU),
             (unsigned)((ip >> 16) & 0xFFU),
             (unsigned)((ip >> 8) & 0xFFU),
             (unsigned)(ip & 0xFFU));
}

static void get_sta_ip(char *ip, size_t ip_size)
{
    esp_netif_ip_info_t info;

    memset(&info, 0, sizeof(info));
    snprintf(ip, ip_size, "0.0.0.0");

    esp_err_t err = wifi_manager_get_sta_ip_info(&info);
    if (err != ESP_OK || info.ip.addr == 0) {
        memset(&info, 0, sizeof(info));
        err = wifi_manager_get_ap_ip_info(&info);
    }

    if (err == ESP_OK && info.ip.addr != 0) {
        snprintf(ip, ip_size, IPSTR, IP2STR(&info.ip));
    }
}

static void build_usn(char *out, size_t out_size,
                      const char *target)
{
    if (strcmp(target, "upnp:rootdevice") == 0) {
        snprintf(out, out_size, "%s::upnp:rootdevice", UPNP_UUID);
    } else if (strcmp(target, UPNP_UUID) == 0) {
        snprintf(out, out_size, "%s", UPNP_UUID);
    } else {
        snprintf(out, out_size, "%s::%s", UPNP_UUID, target);
    }
}

static bool get_http_header(const char *request,
                            const char *name,
                            char *value,
                            size_t value_size)
{
    if (!request || !name || !value || value_size == 0) {
        return false;
    }

    value[0] = '\0';

    const size_t name_len = strlen(name);
    const char *line = strchr(request, '\n');

    if (!line) {
        return false;
    }

    ++line;

    while (*line) {
        const char *line_end = strchr(line, '\n');

        if (!line_end) {
            line_end = line + strlen(line);
        }

        if (line_end == line ||
            (line_end == line + 1 && line[0] == '\r')) {
            break;
        }

        const char *colon = memchr(
            line, ':', (size_t)(line_end - line));

        if (colon &&
            (size_t)(colon - line) == name_len &&
            strncasecmp(line, name, name_len) == 0) {

            const char *start = colon + 1;

            while (start < line_end &&
                   (*start == ' ' || *start == '\t')) {
                ++start;
            }

            size_t len = (size_t)(line_end - start);

            while (len &&
                   (start[len - 1] == '\r' ||
                    start[len - 1] == ' ' ||
                    start[len - 1] == '\t')) {
                --len;
            }

            if (len >= value_size) {
                len = value_size - 1;
            }

            memcpy(value, start, len);
            value[len] = '\0';

            return true;
        }

        line = (*line_end == '\n') ? line_end + 1 : line_end;
    }

    return false;
}

/* ---------------------------------------------------------------
 * SSDP NOTIFY
 * ------------------------------------------------------------- */

static int send_notify(int sock,
                       const char *target,
                       const char *nts,
                       const char *ip)
{
    char packet[768];
    char usn[256];

    build_usn(usn, sizeof(usn), target);

    int len;

    if (strcmp(nts, "ssdp:alive") == 0) {
        len = snprintf(packet, sizeof(packet),
            "NOTIFY * HTTP/1.1\r\n"
            "HOST: %s:%u\r\n"
            "CACHE-CONTROL: max-age=%u\r\n"
            "LOCATION: http://%s:%u%s\r\n"
            "NT: %s\r\n"
            "NTS: %s\r\n"
            "SERVER: " FIRMWARE_VERSION
            "/ESP-IDF UPnP/1.1 " MODEL_NUMBER "/1.0\r\n"
            "USN: %s\r\n"
            "\r\n",
            MCAST_IP, (unsigned)UPNP_PORT,
            (unsigned)UPNP_MAX_AGE_SECONDS,
            ip, (unsigned)HTTP_PORT,
            UPNP_DEVICE_XML_PATH,
            target, nts, usn);
    } else {
        len = snprintf(packet, sizeof(packet),
            "NOTIFY * HTTP/1.1\r\n"
            "HOST: %s:%u\r\n"
            "NT: %s\r\n"
            "NTS: %s\r\n"
            "USN: %s\r\n"
            "\r\n",
            MCAST_IP, (unsigned)UPNP_PORT,
            target, nts, usn);
    }

    if (len <= 0 || (size_t)len >= sizeof(packet)) {
        return -1;
    }

    struct sockaddr_in destination = {
        .sin_family = AF_INET,
        .sin_port = htons(UPNP_PORT)
    };

    if (inet_aton(MCAST_IP, &destination.sin_addr) == 0) {
        return -1;
    }

    return sendto(sock, packet, (size_t)len, 0,
                  (struct sockaddr *)&destination,
                  sizeof(destination));
}

static void announce_all(int sock, const char *nts)
{
    char ip[16];

    get_sta_ip(ip, sizeof(ip));

    if (strcmp(ip, "0.0.0.0") == 0) {
        ESP_LOGW(TAG, "SSDP announcement пропущено: немає IP активного Wi-Fi інтерфейсу");
        return;
    }

    for (size_t i = 0;
         i < sizeof(ssdp_targets) / sizeof(ssdp_targets[0]);
         ++i) {

        if (send_notify(sock, ssdp_targets[i], nts, ip) < 0) {
            ESP_LOGW(TAG,
                     "SSDP NOTIFY %s (%s) не надіслано: errno=%d",
                     nts, ssdp_targets[i], errno);
        }
    }

    ESP_LOGI(TAG, "SSDP NOTIFY %s на %s:%u",
             nts, MCAST_IP, (unsigned)UPNP_PORT);
}

/* ---------------------------------------------------------------
 * SSDP M-SEARCH response
 * ------------------------------------------------------------- */

static int send_search_response(int sock,
                                const struct sockaddr_in *sender,
                                socklen_t sender_len,
                                const char *target)
{
    char packet[768];
    char usn[256];
    char ip[16];

    build_usn(usn, sizeof(usn), target);
    get_sta_ip(ip, sizeof(ip));

    if (strcmp(ip, "0.0.0.0") == 0) {
        return -1;
    }

    const int len = snprintf(packet, sizeof(packet),
        "HTTP/1.1 200 OK\r\n"
        "CACHE-CONTROL: max-age=%u\r\n"
        "EXT:\r\n"
        "LOCATION: http://%s:%u%s\r\n"
        "SERVER: " FIRMWARE_VERSION
        "/ESP-IDF UPnP/1.1 " MODEL_NUMBER "/1.0\r\n"
        "ST: %s\r\n"
        "USN: %s\r\n"
        "\r\n",
        (unsigned)UPNP_MAX_AGE_SECONDS,
        ip, (unsigned)HTTP_PORT,
        UPNP_DEVICE_XML_PATH,
        target, usn);

    if (len <= 0 || (size_t)len >= sizeof(packet)) {
        return -1;
    }

    return sendto(sock, packet, (size_t)len, 0,
                  (const struct sockaddr *)sender, sender_len);
}

static void handle_msearch(int sock,
                           const char *request,
                           const struct sockaddr_in *sender,
                           socklen_t sender_len)
{
    if (strncasecmp(request, "M-SEARCH ", 9) != 0) {
        return;
    }

    char man[64] = {0};
    char st[192] = {0};

    if (!get_http_header(request, "MAN", man, sizeof(man)) ||
        !get_http_header(request, "ST", st, sizeof(st))) {
        return;
    }

    if (strstr(man, "ssdp:discover") == NULL) {
        return;
    }

    if (strcasecmp(st, "ssdp:all") == 0) {
        for (size_t i = 0;
             i < sizeof(ssdp_targets) / sizeof(ssdp_targets[0]);
             ++i) {

            if (send_search_response(sock, sender, sender_len,
                                     ssdp_targets[i]) < 0) {
                ESP_LOGW(TAG,
                         "SSDP відповідь для %s не надіслана: errno=%d",
                         ssdp_targets[i], errno);
            }
        }

        return;
    }

    for (size_t i = 0;
         i < sizeof(ssdp_targets) / sizeof(ssdp_targets[0]);
         ++i) {

        if (strcasecmp(st, ssdp_targets[i]) == 0) {
            if (send_search_response(sock, sender, sender_len, st) < 0) {
                ESP_LOGW(TAG,
                         "SSDP відповідь для ST=%s не надіслана: errno=%d",
                         st, errno);
            } else {
                char sender_ip[16];

                ipv4_to_string(sender->sin_addr.s_addr,
                               sender_ip, sizeof(sender_ip));

                ESP_LOGI(TAG, "SSDP M-SEARCH від %s:%u, ST=%s",
                         sender_ip,
                         (unsigned)ntohs(sender->sin_port),
                         st);
            }

            return;
        }
    }
}

/* ---------------------------------------------------------------
 * SSDP task
 * ------------------------------------------------------------- */

static void upnp_ssdp_task(void *argument)
{
    (void)argument;

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);

    if (sock < 0) {
        ESP_LOGE(TAG, "Не вдалося створити SSDP socket: errno=%d",
                 errno);
        s_started = false;
        signal_start_result(ESP_FAIL);
        vTaskDelete(NULL);
        return;
    }

    int reuse = 1;

    (void)setsockopt(sock, SOL_SOCKET, SO_REUSEADDR,
                     &reuse, sizeof(reuse));

    struct sockaddr_in local_addr = {
        .sin_family = AF_INET,
        .sin_port = htons(UPNP_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY)
    };

    if (bind(sock, (struct sockaddr *)&local_addr,
             sizeof(local_addr)) < 0) {

        ESP_LOGE(TAG, "SSDP bind UDP/%u не вдався: errno=%d",
                 (unsigned)UPNP_PORT, errno);

        close(sock);
        s_started = false;
        signal_start_result(ESP_FAIL);
        vTaskDelete(NULL);
        return;
    }

    struct ip_mreq membership;
    memset(&membership, 0, sizeof(membership));

    if (inet_aton(MCAST_IP, &membership.imr_multiaddr) == 0) {
        ESP_LOGE(TAG, "Некоректна SSDP multicast-адреса");

        close(sock);
        s_started = false;
        signal_start_result(ESP_FAIL);
        vTaskDelete(NULL);
        return;
    }

    esp_netif_ip_info_t ip_info;
    memset(&ip_info, 0, sizeof(ip_info));

    esp_err_t ip_err = wifi_manager_get_sta_ip_info(&ip_info);
    if (ip_err != ESP_OK || ip_info.ip.addr == 0) {
        memset(&ip_info, 0, sizeof(ip_info));
        ip_err = wifi_manager_get_ap_ip_info(&ip_info);
    }

    if (ip_err == ESP_OK && ip_info.ip.addr != 0) {
        membership.imr_interface.s_addr = ip_info.ip.addr;

        struct in_addr multicast_interface = {
            .s_addr = ip_info.ip.addr
        };

        (void)setsockopt(sock, IPPROTO_IP, IP_MULTICAST_IF,
                         &multicast_interface,
                         sizeof(multicast_interface));
    } else {
        membership.imr_interface.s_addr = htonl(INADDR_ANY);
    }

    if (setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP,
                   &membership, sizeof(membership)) < 0) {

        ESP_LOGE(TAG, "SSDP IP_ADD_MEMBERSHIP помилка: errno=%d",
                 errno);

        close(sock);
        s_started = false;
        signal_start_result(ESP_FAIL);
        vTaskDelete(NULL);
        return;
    }

    unsigned char ttl = 2;

    (void)setsockopt(sock, IPPROTO_IP, IP_MULTICAST_TTL,
                     &ttl, sizeof(ttl));

    struct timeval timeout = {
        .tv_sec = 0,
        .tv_usec = 500000
    };

    (void)setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO,
                     &timeout, sizeof(timeout));

    s_ssdp_socket = sock;
    signal_start_result(ESP_OK);

    ESP_LOGI(TAG,
             "UPnP/SSDP слухає %s:%u; опис: http://<DEVICE-IP>:%u%s",
             MCAST_IP, (unsigned)UPNP_PORT,
             (unsigned)HTTP_PORT, UPNP_DEVICE_XML_PATH);

    announce_all(sock, "ssdp:alive");

    TickType_t last_announce = xTaskGetTickCount();

    const TickType_t announce_period =
        pdMS_TO_TICKS((UPNP_MAX_AGE_SECONDS / 2U) * 1000U);

    while (!s_stop_requested) {
        struct sockaddr_in sender;
        socklen_t sender_len = sizeof(sender);

        const int len = recvfrom(sock,
                                 s_rx_buffer,
                                 sizeof(s_rx_buffer) - 1U,
                                 0,
                                 (struct sockaddr *)&sender,
                                 &sender_len);

        if (len > 0) {
            s_rx_buffer[len] = '\0';

            handle_msearch(sock, s_rx_buffer,
                           &sender, sender_len);
        } else if (len < 0 &&
                   errno != EAGAIN &&
                   errno != EWOULDBLOCK &&
                   errno != EINTR) {

            ESP_LOGW(TAG, "SSDP recvfrom помилка: errno=%d", errno);
        }

        if ((xTaskGetTickCount() - last_announce) >= announce_period) {
            announce_all(sock, "ssdp:alive");
            last_announce = xTaskGetTickCount();
        }
    }

    announce_all(sock, "ssdp:byebye");
    close(sock);
    s_ssdp_socket = -1;
    s_started = false;
    s_task_handle = NULL;
    vTaskDelete(NULL);
}

/* ---------------------------------------------------------------
 * UPnP device description
 * ------------------------------------------------------------- */

static const char upnp_device_xml_template[] =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
    "<root xmlns=\"urn:schemas-upnp-org:device-1-0\">"
    "<specVersion><major>1</major><minor>0</minor></specVersion>"
    "<device><deviceType>" UPNP_DEVICE_TYPE "</deviceType>"
    "<friendlyName>" DEVICE_NAME "</friendlyName>"
    "<manufacturer>" MANUFACTURER "</manufacturer>"
    "<manufacturerURL>http://plotter.local/manufacturer</manufacturerURL>"
    "<modelName>" MODEL_NAME "</modelName>"
    "<modelNumber>" MODEL_NUMBER "</modelNumber>"
    "<serialNumber>" SERIAL_NUMBER "</serialNumber>"
    "<modelURL>http://plotter.local/model</modelURL>"
    "<UDN>" UPNP_UUID "</UDN>"
    "<presentationURL>http://plotter.local/</presentationURL>"
    "<serviceList><service>"
    "<serviceType>" UPNP_PRINT_SERVICE_TYPE "</serviceType>"
    "<serviceId>urn:upnp-org:serviceId:1</serviceId>"
    "<SCPDURL>/upnp/PrintBasic.xml</SCPDURL>"
    "<controlURL>/upnp/control/PrintBasic</controlURL>"
    "<eventSubURL>/upnp/event/PrintBasic</eventSubURL>"
    "</service></serviceList></device></root>";

static const char upnp_scpd_xml[] =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
    "<scpd xmlns=\"urn:schemas-upnp-org:service-1-0\">"
    "<specVersion><major>1</major><minor>0</minor></specVersion>"
    "<actionList>"
    "<action><name>CreateJob</name></action>"
    "<action><name>CancelJob</name></action>"
    "<action><name>GetPrinterAttributes</name></action>"
    "<action><name>GetJobAttributes</name></action>"
    "</actionList><serviceStateTable>"
    "<stateVariable sendEvents=\"yes\"><name>PrinterState</name><dataType>string</dataType><allowedValueList><allowedValue>idle</allowedValue><allowedValue>processing</allowedValue><allowedValue>stopped</allowedValue></allowedValueList></stateVariable>"
    "<stateVariable sendEvents=\"yes\"><name>PrinterStateReasons</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"yes\"><name>JobIdList</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"yes\"><name>JobEndState</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"yes\"><name>JobMediaSheetsCompleted</name><dataType>ui4</dataType></stateVariable>"
    "</serviceStateTable></scpd>";

static esp_err_t upnp_device_get_device_xml(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/xml; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=1800");
    return httpd_resp_send(req, upnp_device_xml_template, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t upnp_get_scpd(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/xml; charset=utf-8");
    return httpd_resp_send(req, upnp_scpd_xml, HTTPD_RESP_USE_STRLEN);
}

static bool body_has(const char *body, const char *tag, char *out, size_t out_size)
{
    char open_tag[64], close_tag[64];
    snprintf(open_tag, sizeof(open_tag), "<%s>", tag);
    snprintf(close_tag, sizeof(close_tag), "</%s>", tag);
    const char *a = strstr(body, open_tag);
    if (!a) return false;
    a += strlen(open_tag);
    const char *b = strstr(a, close_tag);
    if (!b) return false;
    size_t n = (size_t)(b-a);
    if (n >= out_size) n = out_size-1;
    memcpy(out, a, n); out[n] = 0;
    return true;
}

static esp_err_t upnp_soap_control(httpd_req_t *req)
{
    if (req->content_len == 0 || req->content_len > 4096)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid SOAP body size");
    char *body = calloc(1, req->content_len + 1);
    if (!body) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    int got = 0;
    while (got < req->content_len) {
        int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n <= 0) { free(body); return ESP_FAIL; }
        got += n;
    }
    char action[64] = {0};
    /* SOAPAction має вигляд "service-type#Action". */
    char soap_action[160] = {0};
    if (httpd_req_get_hdr_value_str(req, "SOAPAction", soap_action, sizeof(soap_action)) == ESP_OK) {
        char *hash = strrchr(soap_action, '#');
        if (hash) {
            ++hash;
            size_t n = strcspn(hash, "\"");
            if (n >= sizeof(action)) n = sizeof(action) - 1;
            memcpy(action, hash, n); action[n] = 0;
        }
    }
    /* Деякі клієнти некоректно формують SOAPAction — визначаємо за тілом. */
    if (!action[0]) {
        if (strstr(body, ":CreateJob") || strstr(body, "<CreateJob")) strcpy(action, "CreateJob");
        else if (strstr(body, ":CancelJob") || strstr(body, "<CancelJob")) strcpy(action, "CancelJob");
        else if (strstr(body, ":GetPrinterAttributes") || strstr(body, "<GetPrinterAttributes")) strcpy(action, "GetPrinterAttributes");
        else if (strstr(body, ":GetJobAttributes") || strstr(body, "<GetJobAttributes")) strcpy(action, "GetJobAttributes");
    }
    char response[1200];
    const char *state = "idle";
#if defined(UPNP_PRINTER_STATE) && UPNP_PRINTER_STATE == UPNP_STATE_PROCESSING
    state = "processing";
#elif defined(UPNP_PRINTER_STATE) && UPNP_PRINTER_STATE == UPNP_STATE_STOPPED
    state = "stopped";
#endif
    if (!strcmp(action,"CreateJob")) {
        s_job_id++; if (s_job_id <= 0) s_job_id = 1;
        s_job_active = true; s_job_bytes = 0;
        char ip[16]; get_sta_ip(ip,sizeof(ip));
        snprintf(response,sizeof(response), "<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body><u:CreateJobResponse xmlns:u=\"%s\"><JobId>%d</JobId><DataSink>http://%s:%u/upnp/datasink</DataSink></u:CreateJobResponse></s:Body></s:Envelope>", UPNP_PRINT_SERVICE_TYPE, s_job_id, ip, (unsigned)HTTP_PORT);
    } else if (!strcmp(action,"CancelJob")) {
        s_job_active = false;
        snprintf(response,sizeof(response),"<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body><u:CancelJobResponse xmlns:u=\"%s\"></u:CancelJobResponse></s:Body></s:Envelope>",UPNP_PRINT_SERVICE_TYPE);
    } else if (!strcmp(action,"GetPrinterAttributes")) {
        snprintf(response,sizeof(response),"<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body><u:GetPrinterAttributesResponse xmlns:u=\"%s\"><PrinterState>%s</PrinterState><PrinterStateReasons>none</PrinterStateReasons><JobIdList>%s</JobIdList></u:GetPrinterAttributesResponse></s:Body></s:Envelope>",UPNP_PRINT_SERVICE_TYPE,state,s_job_active?"1":"");
    } else if (!strcmp(action,"GetJobAttributes")) {
        snprintf(response,sizeof(response),"<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body><u:GetJobAttributesResponse xmlns:u=\"%s\"><JobName>HPGL test job</JobName><JobOriginatingUserName>UPnP client</JobOriginatingUserName><JobMediaSheetsCompleted>0</JobMediaSheetsCompleted></u:GetJobAttributesResponse></s:Body></s:Envelope>",UPNP_PRINT_SERVICE_TYPE);
    } else {
        free(body); httpd_resp_set_status(req,"500 Internal Server Error");
        httpd_resp_set_type(req,"text/xml");
        return httpd_resp_sendstr(req,"<s:Fault xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><faultcode>s:Client</faultcode><faultstring>Invalid Action</faultstring></s:Fault>");
    }
    free(body);
    httpd_resp_set_type(req,"text/xml; charset=utf-8");
    httpd_resp_set_hdr(req,"EXT","");
    return httpd_resp_sendstr(req,response);
}

static esp_err_t upnp_datasink(httpd_req_t *req)
{
    if (!s_job_active) return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "No active job");
    char buf[512]; int remaining = req->content_len;
    while (remaining > 0) {
        int want = remaining > (int)sizeof(buf) ? sizeof(buf) : remaining;
        int n = httpd_req_recv(req, buf, want);
        if (n <= 0) return ESP_FAIL;
        s_job_bytes += (uint32_t)n; remaining -= n;
        ESP_LOG_BUFFER_HEXDUMP(TAG, buf, n, ESP_LOG_DEBUG);
    }
    ESP_LOGI(TAG,"DataSink: прийнято %lu байт HPGL (поки без реального друку)",(unsigned long)s_job_bytes);
    httpd_resp_set_status(req,"200 OK");
    return httpd_resp_sendstr(req,"OK");
}

static esp_err_t upnp_event_stub(httpd_req_t *req)
{
    /* GENA потребує обробки SUBSCRIBE/renew/UNSUBSCRIBE та NOTIFY. */
    httpd_resp_set_status(req,"501 Not Implemented");
    return httpd_resp_sendstr(req,"GENA subscription not implemented");
}

/* ---------------------------------------------------------------
 * HTTP handler registration
 * ------------------------------------------------------------- */

static const httpd_uri_t upnp_device_xml = { .uri=UPNP_DEVICE_XML_PATH, .method=HTTP_GET, .handler=upnp_device_get_device_xml };
static const httpd_uri_t upnp_scpd_uri = { .uri="/upnp/PrintBasic.xml", .method=HTTP_GET, .handler=upnp_get_scpd };
static const httpd_uri_t upnp_control_uri = { .uri="/upnp/control/PrintBasic", .method=HTTP_POST, .handler=upnp_soap_control };
static const httpd_uri_t upnp_datasink_uri = { .uri="/upnp/datasink", .method=HTTP_POST, .handler=upnp_datasink };
static const httpd_uri_t upnp_event_uri = { .uri="/upnp/event/PrintBasic", .method=HTTP_NOTIFY, .handler=upnp_event_stub };

esp_err_t upnp_register_http_handlers(httpd_handle_t http_server)
{
    if (!http_server) return ESP_ERR_INVALID_ARG;
    const httpd_uri_t *uris[] = { &upnp_device_xml, &upnp_scpd_uri, &upnp_control_uri, &upnp_datasink_uri, &upnp_event_uri };
    for (size_t i=0; i<sizeof(uris)/sizeof(uris[0]); ++i) {
        esp_err_t err = httpd_register_uri_handler(http_server, uris[i]);
        if (err != ESP_OK) { ESP_LOGE(TAG,"UPnP URI registration failed: %s",esp_err_to_name(err)); return err; }
    }
    ESP_LOGI(TAG,"UPnP HTTP endpoints registered (GENA is a stub)");
    return ESP_OK;
}

/* ---------------------------------------------------------------
 * UPnP start
 * ------------------------------------------------------------- */

esp_err_t upnp_start(httpd_handle_t http_server)
{
    if (s_started) return ESP_OK;

    /* Register HTTP endpoints before SSDP can advertise this device. */
    esp_err_t err = upnp_register_http_handlers(http_server);
    if (err != ESP_OK) return err;

    if (!s_start_sem) s_start_sem = xSemaphoreCreateBinary();
    if (!s_start_sem) return ESP_ERR_NO_MEM;
    (void)xSemaphoreTake(s_start_sem, 0);

    s_start_result = ESP_FAIL;
    s_stop_requested = false;
    s_started = true;

    const BaseType_t result = xTaskCreate(
        upnp_ssdp_task,
        "wsd_upnp_ssdp",
        UPNP_TASK_STACK_SIZE,
        NULL,
        (UBaseType_t)UPNP_TASK_PRIORITY,
        &s_task_handle
    );

    if (result != pdPASS) {
        s_started = false;
        ESP_LOGE(TAG, "Не вдалося створити UPnP/SSDP task");
        return ESP_ERR_NO_MEM;
    }

    if (xSemaphoreTake(s_start_sem, pdMS_TO_TICKS(3000)) != pdTRUE) {
        s_stop_requested = true;
        if (s_ssdp_socket >= 0) shutdown(s_ssdp_socket, SHUT_RDWR);
        return ESP_ERR_TIMEOUT;
    }
    return s_start_result;
}

esp_err_t upnp_stop(void)
{
    if (!s_started) return ESP_OK;
    s_stop_requested = true;
    if (s_ssdp_socket >= 0) shutdown(s_ssdp_socket, SHUT_RDWR);

    for (int i = 0; i < 30 && s_started; ++i)
        vTaskDelay(pdMS_TO_TICKS(100));

    return s_started ? ESP_ERR_TIMEOUT : ESP_OK;
}

#else /* UPNP_ENABLE = 0 */

esp_err_t upnp_start(httpd_handle_t server)
{
    ESP_LOGW(TAG, "вимкнено конфігурацією");
    return ESP_OK;
}

esp_err_t upnp_stop(void) { return ESP_OK; }


#endif /* UPNP end */
