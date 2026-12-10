#include "network_printer.h"
#include "wifi_manager.h"
#include <stdlib.h>
#include <string.h>

#if (MDNS_ENABLE)
#include "mdns.h"

static bool s_mdns_started = false;
#define _STR(x) #x
#define STR(x)  _STR(x)

esp_err_t wsd_printer_mdns_start(void)
{
    static const char *TAG = "mDNS";
    if (s_mdns_started) {
        ESP_LOGD(TAG, "Cервіс вже запущено");
        return ESP_OK;
    }

    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mdns_init: %s", esp_err_to_name(err));
        return err;
    }
    // ESP_LOGI(TAG, "mDNS init OK");

    err = mdns_hostname_set(MDNS_HOSTNAME);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mdns_hostname_set: %s", esp_err_to_name(err));
        mdns_free();
        return err;
    }
    // ESP_LOGI(TAG, "Hostname: %s.local", MDNS_HOSTNAME);

    err = mdns_instance_name_set(DEVICE_NAME);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mdns_instance_name_set: %s", esp_err_to_name(err));
        mdns_free();
        return err;
    }
    // ESP_LOGI(TAG, "Devicename: %s", DEVICE_NAME);

    static const mdns_txt_item_t hpgl_txt_data[] = {
        {"txtvers", "1"},                          // завжди перший ключ (версія TXT-запису)
        {"qtotal",  "1"},                           // кількість черг друку
        {"ty",      MANUFACTURER " " MODEL_NAME},   // назва моделі принтера для відображення користувачу
        // {"product", "(Text only)"},                // назва продукту в дужках для підбору драйвера/профілю
        {"product", "(HPGL Plotter)"},                // назва продукту в дужках для підбору драйвера/профілю
        {"pdl",     MDNS_PRINTER_PDL_VALUE},               // підтримувані формати друку (критично для старту завдання).
        {"note",    "HPGL stream converted to GRBL G-code" },
        {"adminurl", "http://" MDNS_HOSTNAME ".local:" STR(HTTP_PORT) "/"}
    };

    static const mdns_txt_item_t grbl_txt_data[] = {
        {"txtvers", "1"},
        // {"qtotal",  "1"},                           // кількість черг друку
        // {"pdl",     MDNS_GRBL_PDL_VALUE},               // підтримувані формати (критично для старту завдання).
        {"proto",   "grbl"},
        {"note",    "Direct GRBL G-code control"}
    };

    err = mdns_service_add(
        DEVICE_NAME,
        MDNS_PRINTER_SERVICE_TYPE,
        MDNS_SERVICE_PROTO,
        PRINT_PORT,
        (mdns_txt_item_t *)hpgl_txt_data,
        sizeof(hpgl_txt_data) / sizeof(hpgl_txt_data[0])
    );

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HPGL service: %s", esp_err_to_name(err));
        mdns_free();
        return err;
    }
    // ESP_LOGI(TAG, "Додано HPGL службу порт TCP/%u", PRINT_PORT);

    err = mdns_service_add(
        DEVICE_NAME,
        MDNS_GRBL_SERVICE_TYPE,
        MDNS_SERVICE_PROTO,
        GRBL_PORT,
        (mdns_txt_item_t *)grbl_txt_data,
        sizeof(grbl_txt_data) / sizeof(grbl_txt_data[0])
    );

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "GRBL service: %s", esp_err_to_name(err));
        mdns_free();
        return err;
    }
    // ESP_LOGI(TAG, "Додано GRBL  службу порт TCP/%u", GRBL_PORT);

    s_mdns_started = true;

    ESP_LOGI(TAG, "Run %s.local, "DEVICE_NAME" (HPGL)TCP/%u, (GRBL)TCP/%u",
             MDNS_HOSTNAME, PRINT_PORT, GRBL_PORT);

    return ESP_OK;
}
#else  // MDNS_ENABLE END
esp_err_t wsd_printer_mdns_start(void)
{
    ESP_LOGE("mDNS","сервіс вимкнено");
    return ESP_OK;
}
#endif /* mDNS service end */

/* ============ UPnP / SSDP Discovery =========================== */
#if UPNP_ENABLE

static const char *TAG = "UPNP";
static char s_rx_buffer[RX_BUFFER_SIZE];
static bool s_started = false;

/* Усі SSDP-представлення нашого пристрою */
static const char *const ssdp_targets[] = {
    "upnp:rootdevice",
    UPNP_UUID,
    UPNP_DEVICE_TYPE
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

    if (wifi_manager_get_sta_ip_info(&info) == ESP_OK &&
        info.ip.addr != 0) {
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
        ESP_LOGW(TAG, "SSDP announcement пропущено: немає IP STA");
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

static void wsd_printer_upnp_ssdp_task(void *argument)
{
    (void)argument;

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);

    if (sock < 0) {
        ESP_LOGE(TAG, "Не вдалося створити SSDP socket: errno=%d",
                 errno);
        s_started = false;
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
        vTaskDelete(NULL);
        return;
    }

    struct ip_mreq membership;
    memset(&membership, 0, sizeof(membership));

    if (inet_aton(MCAST_IP, &membership.imr_multiaddr) == 0) {
        ESP_LOGE(TAG, "Некоректна SSDP multicast-адреса");

        close(sock);
        s_started = false;
        vTaskDelete(NULL);
        return;
    }

    esp_netif_ip_info_t ip_info;
    memset(&ip_info, 0, sizeof(ip_info));

    if (wifi_manager_get_sta_ip_info(&ip_info) == ESP_OK &&
        ip_info.ip.addr != 0) {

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
        vTaskDelete(NULL);
        return;
    }

    unsigned char ttl = 2;

    (void)setsockopt(sock, IPPROTO_IP, IP_MULTICAST_TTL,
                     &ttl, sizeof(ttl));

    struct timeval timeout = {
        .tv_sec = 10,
        .tv_usec = 0
    };

    (void)setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO,
                     &timeout, sizeof(timeout));

    ESP_LOGI(TAG,
             "UPnP/SSDP слухає %s:%u; опис: http://<STA-IP>:%u%s",
             MCAST_IP, (unsigned)UPNP_PORT,
             (unsigned)HTTP_PORT, UPNP_DEVICE_XML_PATH);

    announce_all(sock, "ssdp:alive");

    TickType_t last_announce = xTaskGetTickCount();

    const TickType_t announce_period =
        pdMS_TO_TICKS((UPNP_MAX_AGE_SECONDS / 2U) * 1000U);

    for (;;) {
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
}

/* ---------------------------------------------------------------
 * UPnP start
 * ------------------------------------------------------------- */

esp_err_t wsd_printer_upnp_start(void)
{
    if (s_started) {
        return ESP_OK;
    }

    s_started = true;

    const BaseType_t result = xTaskCreate(
        wsd_printer_upnp_ssdp_task,
        "wsd_upnp_ssdp",
        UPNP_TASK_STACK_SIZE,
        NULL,
        (UBaseType_t)UPNP_TASK_PRIORITY,
        NULL
    );

    if (result != pdPASS) {
        s_started = false;
        ESP_LOGE(TAG, "Не вдалося створити UPnP/SSDP task");
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

/* ---------------------------------------------------------------
 * UPnP device description
 * ------------------------------------------------------------- */

static esp_err_t wsd_printer_upnp_device_get_device_xml(
    httpd_req_t *req)
{
    char xml[UPNP_XML_BUFFER_SIZE];
    char ip[16];

    get_sta_ip(ip, sizeof(ip));

    const int len = snprintf(xml, sizeof(xml),
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
        "<root xmlns=\"urn:schemas-upnp-org:device-1-0\">"
        "<specVersion>"
        "<major>1</major>"
        "<minor>0</minor>"
        "</specVersion>"
        "<URLBase>http://%s:%u/</URLBase>"
        "<device>"
        "<deviceType>%s</deviceType>"
        "<friendlyName>%s</friendlyName>"
        "<manufacturer>%s</manufacturer>"
        "<modelName>%s</modelName>"
        "<serialNumber>%s</serialNumber>"
        "<UDN>%s</UDN>"
        "<presentationURL>http://%s:%u/</presentationURL>"
        "</device>"
        "</root>",

        ip, (unsigned)HTTP_PORT,
        UPNP_DEVICE_TYPE,
        DEVICE_NAME,
        MANUFACTURER,
        MODEL_NAME,
        SERIAL_NUMBER,
        UPNP_UUID,
        ip, (unsigned)HTTP_PORT
    );

    if (len < 0 || (size_t)len >= sizeof(xml)) {
        httpd_resp_send_err(req,
                            HTTPD_500_INTERNAL_SERVER_ERROR,
                            "Description too large");
        return ESP_FAIL;
    }

    char cache_control[40];

    snprintf(cache_control, sizeof(cache_control),
             "max-age=%u",
             (unsigned)UPNP_MAX_AGE_SECONDS);

    httpd_resp_set_type(req, "text/xml; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", cache_control);

    return httpd_resp_send(req, xml, len);
}

/* ---------------------------------------------------------------
 * HTTP handler registration
 * ------------------------------------------------------------- */

static const httpd_uri_t wsd_printer_upnp_device_xml = {
    .uri = UPNP_DEVICE_XML_PATH,
    .method = HTTP_GET,
    .handler = wsd_printer_upnp_device_get_device_xml
};

#else /* UPNP_ENABLE = 0 */

esp_err_t wsd_printer_upnp_start(void)
{
    ESP_LOGE("UPNP", "сервіс вимкнено");
    return ESP_OK;
}

#endif /* UPNP end */

esp_err_t wsd_printer_start()
{
    static const char *TAG = "WSD";
    esp_err_t err = wsd_printer_mdns_start();
    if (err != ESP_OK) {
            ESP_LOGE(TAG, "Помилка запуску mDNS сервісу: %s", esp_err_to_name(err));
            return err;
        }

    err = wsd_printer_upnp_start();
    if (err != ESP_OK) {
            ESP_LOGE(TAG, "Помилка запуску UPnP сервісу: %s", esp_err_to_name(err));
            return err;
        }
    // ESP_LOGI(TAG, "UPnP запущено");

    return ESP_OK;
}

esp_err_t wsd_printer_upnp_register_http_handlers(httpd_handle_t server){
    static const char *TAG = "NETWORK DEVICE";
    if (!server) return ESP_ERR_INVALID_ARG;
             esp_err_t err = httpd_register_uri_handler(server, &wsd_printer_upnp_device_xml);
    //if (err == ESP_OK) err = httpd_register_uri_handler(server, &wsd_printer_upnp_PrintBasic_xml);
    //if (err == ESP_OK) err = httpd_register_uri_handler(server, &wsd_printer_upnp_gena_subscribe);
    //if (err == ESP_OK) err = httpd_register_uri_handler(server, &wsd_printer_upnp_gena_unsubscribe);
    //if (err == ESP_OK) err = httpd_register_uri_handler(server, &wsd_printer_upnp_control);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Не вдалося зареєструвати HTTP обробники UPNP: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "HTTP обробники зареєстровано");
    return ESP_OK;

}