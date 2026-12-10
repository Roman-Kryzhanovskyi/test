#include "device_stack.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_http_server.h"
#include "mdns.h"

static const char *TAG = "EPSON_STACK";
static const char *SNMP_TAG = "SNMP161";

/* Допоміжні функції кодування BER/ASN.1 */
static int ber_write_len(uint8_t *out, int len)
{
    if (len < 0x80) {
        out[0] = (uint8_t)len;
        return 1;
    }
    uint8_t tmp[4];
    int n = 0;
    int v = len;
    while (v > 0 && n < 4) {
        tmp[n++] = (uint8_t)(v & 0xFF);
        v >>= 8;
    }
    out[0] = (uint8_t)(0x80 | n);
    for (int i = 0; i < n; i++) {
        out[1 + i] = tmp[n - 1 - i];
    }
    return 1 + n;
}

static int ber_wrap_tlv(uint8_t tag, const uint8_t *val, int val_len, uint8_t *out, int out_cap)
{
    uint8_t len_buf[5];
    int l_sz = ber_write_len(len_buf, val_len);
    int total = 1 + l_sz + val_len;
    if (total > out_cap) {
        return -1;
    }
    out[0] = tag;
    memcpy(out + 1, len_buf, l_sz);
    if (val_len > 0 && val) {
        memcpy(out + 1 + l_sz, val, val_len);
    }
    return total;
}

static int ber_encode_int(int32_t v, uint8_t *out, int out_cap)
{
    uint8_t b[4];
    b[0] = (uint8_t)((v >> 24) & 0xFF);
    b[1] = (uint8_t)((v >> 16) & 0xFF);
    b[2] = (uint8_t)((v >> 8) & 0xFF);
    b[3] = (uint8_t)(v & 0xFF);

    int start = 0;
    while (start < 3) {
        if (b[start] == 0x00 && (b[start + 1] & 0x80) == 0) {
            start++;
        } else if (b[start] == 0xFF && (b[start + 1] & 0x80) != 0) {
            start++;
        } else {
            break;
        }
    }
    return ber_wrap_tlv(0x02, b + start, 4 - start, out, out_cap);
}

static int ber_encode_timeticks(uint32_t ticks_cs, uint8_t *out, int out_cap)
{
    uint8_t b[4];
    b[0] = (uint8_t)((ticks_cs >> 24) & 0xFF);
    b[1] = (uint8_t)((ticks_cs >> 16) & 0xFF);
    b[2] = (uint8_t)((ticks_cs >> 8) & 0xFF);
    b[3] = (uint8_t)(ticks_cs & 0xFF);

    int start = 0;
    while (start < 3 && b[start] == 0x00 && (b[start + 1] & 0x80) == 0) {
        start++;
    }
    return ber_wrap_tlv(0x43, b + start, 4 - start, out, out_cap);
}

static int ber_encode_octet_str(const char *s, uint8_t *out, int out_cap)
{
    int len = s ? (int)strlen(s) : 0;
    return ber_wrap_tlv(0x04, (const uint8_t *)s, len, out, out_cap);
}

static int ber_encode_oid_raw(const uint32_t *oids, int oid_cnt, uint8_t *out, int out_cap)
{
    if (oid_cnt < 2) {
        return -1;
    }
    uint8_t body[128];
    int pos = 0;
    body[pos++] = (uint8_t)(oids[0] * 40 + oids[1]);

    for (int i = 2; i < oid_cnt; i++) {
        uint32_t v = oids[i];
        uint8_t enc[6];
        int n = 0;
        enc[n++] = (uint8_t)(v & 0x7F);
        v >>= 7;
        while (v > 0) {
            enc[n++] = (uint8_t)(0x80 | (v & 0x7F));
            v >>= 7;
        }
        for (int j = n - 1; j >= 0; j--) {
            if (pos >= (int)sizeof(body)) {
                return -1;
            }
            body[pos++] = enc[j];
        }
    }
    return ber_wrap_tlv(0x06, body, pos, out, out_cap);
}

static int ber_read_len(const uint8_t *buf, int buf_len, int *pos, int *out_len)
{
    if (*pos >= buf_len) {
        return -1;
    }
    uint8_t first = buf[(*pos)++];
    if ((first & 0x80) == 0) {
        *out_len = first;
        return 0;
    }
    int n = first & 0x7F;
    if (n <= 0 || n > 4 || *pos + n > buf_len) {
        return -1;
    }
    int val = 0;
    for (int i = 0; i < n; i++) {
        val = (val << 8) | buf[(*pos)++];
    }
    *out_len = val;
    return 0;
}

static int ber_decode_oid(const uint8_t *buf, int len, uint32_t *oids, int max_oids)
{
    if (len <= 0 || max_oids < 2) {
        return -1;
    }
    int cnt = 0;
    oids[cnt++] = buf[0] / 40;
    oids[cnt++] = buf[0] % 40;

    int i = 1;
    while (i < len && cnt < max_oids) {
        uint32_t v = 0;
        do {
            if (i >= len) {
                return -1;
            }
            v = (v << 7) | (buf[i] & 0x7F);
        } while ((buf[i++] & 0x80) != 0);
        oids[cnt++] = v;
    }
    return cnt;
}

static bool oid_eq(const uint32_t *a, int a_len, const uint32_t *b, int b_len)
{
    if (a_len != b_len) {
        return false;
    }
    for (int i = 0; i < a_len; i++) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

static int encode_varbind_for_oid(const uint32_t *oids, int oid_cnt, uint8_t *out, int out_cap)
{
    uint8_t oid_tlv[140];
    int oid_tlv_len = ber_encode_oid_raw(oids, oid_cnt, oid_tlv, sizeof(oid_tlv));
    if (oid_tlv_len < 0) {
        return -1;
    }

    uint8_t val_tlv[200];
    int val_len = -1;

    /* Стандартні OID системи (RFC 1213 / MIB-II) */
    static const uint32_t sysDescr[]     = {1, 3, 6, 1, 2, 1, 1, 1, 0};
    static const uint32_t sysObjectID[]  = {1, 3, 6, 1, 2, 1, 1, 2, 0};
    static const uint32_t sysUpTime[]    = {1, 3, 6, 1, 2, 1, 1, 3, 0};
    static const uint32_t sysContact[]   = {1, 3, 6, 1, 2, 1, 1, 4, 0};
    static const uint32_t sysName[]      = {1, 3, 6, 1, 2, 1, 1, 5, 0};
    static const uint32_t sysLocation[]  = {1, 3, 6, 1, 2, 1, 1, 6, 0};
    static const uint32_t sysServices[]  = {1, 3, 6, 1, 2, 1, 1, 7, 0};

    if (oid_eq(oids, oid_cnt, sysDescr, 9)) {
        val_len = ber_encode_octet_str("EPSON L3260 Series", val_tlv, sizeof(val_tlv));
    } else if (oid_eq(oids, oid_cnt, sysObjectID, 9)) {
        static const uint32_t epson_oid[] = {1, 3, 6, 1, 4, 1, 1248, 1, 2, 60, 1};
        val_len = ber_encode_oid_raw(epson_oid, 11, val_tlv, sizeof(val_tlv));
    } else if (oid_eq(oids, oid_cnt, sysUpTime, 9)) {
        uint32_t ticks = (uint32_t)(esp_timer_get_time() / 10000ULL);
        val_len = ber_encode_timeticks(ticks, val_tlv, sizeof(val_tlv));
    } else if (oid_eq(oids, oid_cnt, sysContact, 9)) {
        val_len = ber_encode_octet_str("EPSON", val_tlv, sizeof(val_tlv));
    } else if (oid_eq(oids, oid_cnt, sysName, 9)) {
        val_len = ber_encode_octet_str("EPSON L3260 Series", val_tlv, sizeof(val_tlv));
    } else if (oid_eq(oids, oid_cnt, sysLocation, 9)) {
        val_len = ber_encode_octet_str("Network", val_tlv, sizeof(val_tlv));
    } else if (oid_eq(oids, oid_cnt, sysServices, 9)) {
        val_len = ber_encode_int(72, val_tlv, sizeof(val_tlv));
    } else {
        /* Для невідомих OID повертаємо noSuchObject (0x80) */
        val_len = ber_wrap_tlv(0x80, NULL, 0, val_tlv, sizeof(val_tlv));
    }

    if (val_len < 0) {
        return -1;
    }

    uint8_t pair[340];
    if (oid_tlv_len + val_len > (int)sizeof(pair)) {
        return -1;
    }
    memcpy(pair, oid_tlv, oid_tlv_len);
    memcpy(pair + oid_tlv_len, val_tlv, val_len);
    return ber_wrap_tlv(0x30, pair, oid_tlv_len + val_len, out, out_cap);
}

static int build_snmp_get_response(const uint8_t *rx, int rx_len, uint8_t *tx, int tx_cap)
{
    int pos = 0, seq_len = 0;
    if (rx_len < 10 || rx[pos++] != 0x30 || ber_read_len(rx, rx_len, &pos, &seq_len) < 0) {
        return -1;
    }

    /* Версія SNMP (INTEGER) */
    if (pos + 2 > rx_len || rx[pos++] != 0x02) {
        return -1;
    }
    int ver_len = 0;
    if (ber_read_len(rx, rx_len, &pos, &ver_len) < 0 || pos + ver_len > rx_len) {
        return -1;
    }
    int32_t version = 0;
    for (int i = 0; i < ver_len; i++) {
        version = (version << 8) | rx[pos + i];
    }
    pos += ver_len;

    /* Community (OCTET STRING) */
    if (pos + 2 > rx_len || rx[pos++] != 0x04) {
        return -1;
    }
    int comm_len = 0;
    if (ber_read_len(rx, rx_len, &pos, &comm_len) < 0 || pos + comm_len > rx_len) {
        return -1;
    }
    char comm[64] = {0};
    int copy_c = comm_len < (int)sizeof(comm) - 1 ? comm_len : (int)sizeof(comm) - 1;
    memcpy(comm, rx + pos, copy_c);
    pos += comm_len;

    if (strcmp(comm, "public") != 0) {
        return -1;
    }

    /* PDU: 0xA0 = GetRequest, 0xA1 = GetNextRequest */
    if (pos + 2 > rx_len) {
        return -1;
    }
    uint8_t pdu_tag = rx[pos++];
    if (pdu_tag != 0xA0 && pdu_tag != 0xA1) {
        return -1;
    }
    int pdu_len = 0;
    if (ber_read_len(rx, rx_len, &pos, &pdu_len) < 0 || pos + pdu_len > rx_len) {
        return -1;
    }

    /* Request ID */
    if (pos + 2 > rx_len || rx[pos++] != 0x02) {
        return -1;
    }
    int req_id_len = 0;
    if (ber_read_len(rx, rx_len, &pos, &req_id_len) < 0 || pos + req_id_len > rx_len) {
        return -1;
    }
    uint8_t req_id_tlv[16];
    int req_id_tlv_len = ber_wrap_tlv(0x02, rx + pos, req_id_len, req_id_tlv, sizeof(req_id_tlv));
    if (req_id_tlv_len < 0) {
        return -1;
    }
    pos += req_id_len;

    /* Error status та error index пропускаємо — у відповіді ставимо 0 і 0 */
    for (int k = 0; k < 2; k++) {
        if (pos + 2 > rx_len || rx[pos++] != 0x02) {
            return -1;
        }
        int el = 0;
        if (ber_read_len(rx, rx_len, &pos, &el) < 0 || pos + el > rx_len) {
            return -1;
        }
        pos += el;
    }

    /* VarBindList (SEQUENCE 0x30) */
    if (pos + 2 > rx_len || rx[pos++] != 0x30) {
        return -1;
    }
    int vbl_len = 0;
    if (ber_read_len(rx, rx_len, &pos, &vbl_len) < 0 || pos + vbl_len > rx_len) {
        return -1;
    }
    int vbl_end = pos + vbl_len;

    uint8_t vb_all[420];
    int vb_all_len = 0;

    while (pos < vbl_end) {
        if (pos + 2 > vbl_end || rx[pos++] != 0x30) {
            break;
        }
        int vb_len = 0;
        if (ber_read_len(rx, vbl_end, &pos, &vb_len) < 0 || pos + vb_len > vbl_end) {
            break;
        }
        int vb_end = pos + vb_len;

        if (pos + 2 > vb_end || rx[pos++] != 0x06) {
            pos = vb_end;
            continue;
        }
        int oid_len = 0;
        if (ber_read_len(rx, vb_end, &pos, &oid_len) < 0 || pos + oid_len > vb_end) {
            pos = vb_end;
            continue;
        }

        uint32_t oids[32];
        int oid_cnt = ber_decode_oid(rx + pos, oid_len, oids, 32);
        pos = vb_end;

        if (oid_cnt > 0) {
            uint8_t one_vb[360];
            int one_len = encode_varbind_for_oid(oids, oid_cnt, one_vb, sizeof(one_vb));
            if (one_len > 0 && vb_all_len + one_len <= (int)sizeof(vb_all)) {
                memcpy(vb_all + vb_all_len, one_vb, one_len);
                vb_all_len += one_len;
            }
        }
    }

    uint8_t vbl_tlv[430];
    int vbl_tlv_len = ber_wrap_tlv(0x30, vb_all, vb_all_len, vbl_tlv, sizeof(vbl_tlv));
    if (vbl_tlv_len < 0) {
        return -1;
    }

    uint8_t err_stat_tlv[4];
    uint8_t err_idx_tlv[4];
    int es_len = ber_encode_int(0, err_stat_tlv, sizeof(err_stat_tlv));
    int ei_len = ber_encode_int(0, err_idx_tlv, sizeof(err_idx_tlv));

    uint8_t pdu_body[460];
    int p_pos = 0;
    memcpy(pdu_body + p_pos, req_id_tlv, req_id_tlv_len); p_pos += req_id_tlv_len;
    memcpy(pdu_body + p_pos, err_stat_tlv, es_len);       p_pos += es_len;
    memcpy(pdu_body + p_pos, err_idx_tlv, ei_len);        p_pos += ei_len;
    memcpy(pdu_body + p_pos, vbl_tlv, vbl_tlv_len);        p_pos += vbl_tlv_len;

    /* GetResponse PDU tag = 0xA2 */
    uint8_t pdu_tlv[470];
    int pdu_tlv_len = ber_wrap_tlv(0xA2, pdu_body, p_pos, pdu_tlv, sizeof(pdu_tlv));
    if (pdu_tlv_len < 0) {
        return -1;
    }

    uint8_t ver_tlv[6];
    uint8_t comm_tlv[70];
    int v_len = ber_encode_int(version, ver_tlv, sizeof(ver_tlv));
    int c_len = ber_encode_octet_str(comm, comm_tlv, sizeof(comm_tlv));

    uint8_t msg_body[500];
    int m_pos = 0;
    memcpy(msg_body + m_pos, ver_tlv, v_len);         m_pos += v_len;
    memcpy(msg_body + m_pos, comm_tlv, c_len);        m_pos += c_len;
    memcpy(msg_body + m_pos, pdu_tlv, pdu_tlv_len);   m_pos += pdu_tlv_len;

    return ber_wrap_tlv(0x30, msg_body, m_pos, tx, tx_cap);
}

static void snmp_161_task(void *arg)
{
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (sock < 0) {
        ESP_LOGE(SNMP_TAG, "Не вдалося створити UDP-сокет 161");
        vTaskDelete(NULL);
        return;
    }

    int reuse = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(SNMP_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };

    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ESP_LOGE(SNMP_TAG, "Помилка bind на порт 161");
        close(sock);
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(SNMP_TAG, "SNMPv1 відповідач запущено на UDP :161");

    uint8_t rx[SNMP_MAX_PKT];
    uint8_t tx[SNMP_MAX_PKT];

    while (1) {
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        int len = recvfrom(sock, rx, sizeof(rx), 0, (struct sockaddr *)&from, &from_len);
        if (len <= 0) {
            continue;
        }

        int tx_len = build_snmp_get_response(rx, len, tx, sizeof(tx));
        if (tx_len > 0) {
            sendto(sock, tx, tx_len, 0, (struct sockaddr *)&from, from_len);
        }
    }
}

void start_snmp_161_responder(void)
{
    xTaskCreate(snmp_161_task, "snmp_161", 4096, NULL, 5, NULL);
}
/*
static dev_identity_t s_ident = {
    .uuid = DEV_UUID,
    .uuid_raw = DEV_UUID_RAW,
    .svc_print_uuid = DEV_SVC_PRINT_UUID,
    .svc_scan_uuid = DEV_SVC_SCAN_UUID,
    .manufacturer = DEV_MANUFACTURER,
    .manufacturer_url = DEV_MANUFACTURER_URL,
    .model_name = DEV_MODEL_NAME,
    .model_number = DEV_MODEL_NUMBER,
    .model_url = DEV_MODEL_URL,
    .friendly_name = DEV_FRIENDLY_NAME,
    .serial_number = DEV_SERIAL_NUMBER,
    .fw_version = DEV_FW_VERSION,
    .hostname = DEV_HOSTNAME,
    .ip_str = DEV_IP_DEFAULT,
    .mac_str = DEV_MAC_DEFAULT,
    .http_port = DEV_HTTP_PORT,
    .wsd_port = DEV_WSD_PORT,
    .ssdp_port = DEV_SSDP_PORT,
    .mdns_port = DEV_MDNS_PORT,
    .tcp9100_port = DEV_TCP9100_PORT,
};
*/
static SemaphoreHandle_t s_state_mutex = NULL;
static httpd_handle_t s_http_server = NULL;
static tcp9100_data_cb_t s_data_cb = NULL;
static void *s_data_ctx = NULL;
static volatile bool s_running = false;
static volatile uint32_t s_instance_id = 1;
static volatile uint32_t s_msg_num = 1;
static volatile uint32_t s_sub_num = 1;

static void copy_ip_safe(char *dst, size_t dst_sz)
{
    if (s_state_mutex && xSemaphoreTake(s_state_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        snprintf(dst, dst_sz, "%s", s_ident.ip_str);
        xSemaphoreGive(s_state_mutex);
    } else {
        snprintf(dst, dst_sz, "%s", s_ident.ip_str);
    }
}

static esp_err_t http_root_or_info_handler(httpd_req_t *req)
{
    char ip[16];
    copy_ip_safe(ip, sizeof(ip));

    char html[512];
    snprintf(html, sizeof(html),
             "<html><body>"
             "<h3>%s</h3>"
             "<p>Model: %s | Serial: %s | FW: %s</p>"
             "<p>IP: %s | RAW Port: %u</p>"
             "</body></html>",
             s_ident.friendly_name, s_ident.model_name,
             s_ident.serial_number, s_ident.fw_version,
             ip, s_ident.tcp9100_port);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, html, HTTPD_RESP_USE_STRLEN);
}

static void next_uuid(char *out, size_t out_sz)
{
    uint32_t n = __sync_fetch_and_add(&s_msg_num, 1);
    snprintf(out, out_sz, "urn:uuid:cfe92100-67c4-11d4-a45f-64c6d22e%04x", (unsigned)(n & 0xFFFF));
}

static bool extract_xml_text(const char *xml, const char *tag_name, char *out, size_t out_sz)
{
    if (!xml || !tag_name || !out || out_sz == 0) {
        return false;
    }
    out[0] = '\0';

    char p_colon[64];
    char p_open[64];
    snprintf(p_colon, sizeof(p_colon), ":%s", tag_name);
    snprintf(p_open, sizeof(p_open), "<%s", tag_name);

    const char *p = strstr(xml, p_colon);
    if (!p) {
        p = strstr(xml, p_open);
    }
    if (!p) {
        return false;
    }

    const char *gt = strchr(p, '>');
    if (!gt) {
        return false;
    }
    const char *start = gt + 1;
    const char *lt = strchr(start, '<');
    if (!lt || lt <= start) {
        return false;
    }

    size_t len = (size_t)(lt - start);
    if (len >= out_sz) {
        len = out_sz - 1;
    }
    memcpy(out, start, len);
    out[len] = '\0';
    return true;
}

static void read_full_http_body(httpd_req_t *req, char *buf, size_t buf_sz)
{
    buf[0] = '\0';
    if (req->content_len <= 0 || buf_sz <= 1) {
        return;
    }

    size_t to_read = (size_t)req->content_len;
    if (to_read >= buf_sz) {
        to_read = buf_sz - 1;
    }

    size_t got = 0;
    while (got < to_read) {
        int r = httpd_req_recv(req, buf + got, (int)(to_read - got));
        if (r > 0) {
            got += (size_t)r;
        } else if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        } else {
            /* Клієнт розірвав з'єднання або сталася помилка сокета */
            break;
        }
    }
    buf[got] = '\0';
}

/* ================= TCP 9100 ================= */
static void tcp9100_dispatch(const uint8_t *data, size_t len)
{
    tcp9100_data_cb_t cb = NULL;
    void *ctx = NULL;

    if (s_state_mutex && xSemaphoreTake(s_state_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        cb = s_data_cb;
        ctx = s_data_ctx;
        xSemaphoreGive(s_state_mutex);
    }

#if TCP9100_MONITOR_MODE
    ESP_LOGI(TAG, "[TCP:%u MON] Отримано %u байт", s_ident.tcp9100_port, (unsigned)len);
    ESP_LOG_BUFFER_HEXDUMP("TCP9100", data, len > 128 ? 128 : len, ESP_LOG_INFO);
#endif

    if (cb != NULL) {
        cb(data, len, ctx);
    }
}

static void tcp9100_task(void *arg)
{
    (void)arg;
    int listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen_fd < 0) {
        ESP_LOGE(TAG, "Помилка створення сокета TCP 9100 (errno=%d)", errno);
        vTaskDelete(NULL);
        return;
    }

    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(s_ident.tcp9100_port),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };

    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(listen_fd, 4) != 0) {
        ESP_LOGE(TAG, "Помилка bind/listen TCP %u (errno=%d)", s_ident.tcp9100_port, errno);
        close(listen_fd);
        vTaskDelete(NULL);
        return;
    }

    uint8_t *buf = (uint8_t *)malloc(1024);
    if (!buf) {
        close(listen_fd);
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "TCP %u запущено (MONITOR_MODE=%d)", s_ident.tcp9100_port, TCP9100_MONITOR_MODE);

    while (s_running) {
        struct sockaddr_in cli_addr;
        socklen_t cli_len = sizeof(cli_addr);
        int cli_fd = accept(listen_fd, (struct sockaddr *)&cli_addr, &cli_len);
        if (cli_fd < 0) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        while (s_running) {
            int n = recv(cli_fd, buf, 1024, 0);
            if (n <= 0) {
                break;
            }
            tcp9100_dispatch(buf, (size_t)n);
        }
        close(cli_fd);
    }

    free(buf);
    close(listen_fd);
    vTaskDelete(NULL);
}

/* ================= HTTP / WSD / WDP / UPnP ================= */
static esp_err_t http_fallback_catchall_handler(httpd_req_t *req)
{
    ESP_LOGW(TAG, "Незареєстрований URI (%d): %s", req->method, req->uri);

    char drain[256];
    while (req->content_len > 0) {
        int r = httpd_req_recv(req, drain, sizeof(drain));
        if (r <= 0) {
            break;
        }
    }

    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, "OK", 2);
}

static esp_err_t http_wsd_device_handler(httpd_req_t *req)
{
    char ip[16];
    copy_ip_safe(ip, sizeof(ip));
    char *body = (char *)malloc(8192);
    char *resp = (char *)malloc(5120);
    ESP_LOGI(TAG, "URI: %s len=%d", req->uri, req->content_len);
    if (!body || !resp) {
        free(body);
        free(resp);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory");
    }

    read_full_http_body(req, body, 8192);

    char msg_id[96] = {0};
    extract_xml_text(body, "MessageID", msg_id, sizeof(msg_id));

    char resp_id[64];
    next_uuid(resp_id, sizeof(resp_id));

    snprintf(resp, 5120,
             "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
             "<soap:Envelope "
               "xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
               "xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
               "xmlns:wsx=\"http://schemas.xmlsoap.org/ws/2004/09/mex\" "
               "xmlns:wsd=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\" "
               "xmlns:wsdp=\"http://schemas.xmlsoap.org/ws/2006/02/devprof\" "
               "xmlns:wprt=\"http://schemas.microsoft.com/windows/2006/08/wdp/print\" "
               "xmlns:wscn=\"http://schemas.microsoft.com/windows/2006/08/wdp/scan\">"
               "<soap:Header>"
                 "<wsa:To>http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous</wsa:To>"
                 "<wsa:Action>http://schemas.xmlsoap.org/ws/2004/09/transfer/GetResponse</wsa:Action>"
                 "<wsa:MessageID>%s</wsa:MessageID>"
                 "%s%s%s"
               "</soap:Header>"
               "<soap:Body>"
                 "<wsx:Metadata>"
                   "<wsx:MetadataSection Dialect=\"http://schemas.xmlsoap.org/ws/2006/02/devprof/ThisModel\">"
                     "<wsdp:ThisModel>"
                       "<wsdp:Manufacturer xml:lang=\"en-US\">%s</wsdp:Manufacturer>"
                       "<wsdp:ManufacturerUrl>%s</wsdp:ManufacturerUrl>"
                       "<wsdp:ModelName xml:lang=\"en-US\">%s</wsdp:ModelName>"
                       "<wsdp:ModelNumber>%s</wsdp:ModelNumber>"
                       "<wsdp:ModelUrl>%s</wsdp:ModelUrl>"
                       "<wsdp:PresentationUrl>http://%s:%u/PRESENTATION/BONJOUR</wsdp:PresentationUrl>"
                     "</wsdp:ThisModel>"
                   "</wsx:MetadataSection>"
                   "<wsx:MetadataSection Dialect=\"http://schemas.xmlsoap.org/ws/2006/02/devprof/ThisDevice\">"
                     "<wsdp:ThisDevice>"
                       "<wsdp:FriendlyName xml:lang=\"en-US\">%s</wsdp:FriendlyName>"
                       "<wsdp:FirmwareVersion>%s</wsdp:FirmwareVersion>"
                       "<wsdp:SerialNumber>%s</wsdp:SerialNumber>"
                     "</wsdp:ThisDevice>"
                   "</wsx:MetadataSection>"
                   "<wsx:MetadataSection Dialect=\"http://schemas.xmlsoap.org/ws/2006/02/devprof/Relationship\">"
                     "<wsdp:Relationship Type=\"http://schemas.xmlsoap.org/ws/2006/02/devprof/host\">"
                       "<wsdp:Host>"
                         "<wsa:EndpointReference><wsa:Address>%s</wsa:Address></wsa:EndpointReference>"
                         "<wsdp:Types>wsdp:Device wprt:PrintDeviceType wscn:ScanDeviceType</wsdp:Types>"
                       "</wsdp:Host>"
                       "<wsdp:Hosted>"
                         "<wsa:EndpointReference><wsa:Address>http://%s:%u/WDP/PRINT</wsa:Address></wsa:EndpointReference>"
                         "<wsdp:Types>wprt:PrintServiceType</wsdp:Types>"
                         "<wsdp:ServiceId>%s</wsdp:ServiceId>"
                       "</wsdp:Hosted>"
                       "<wsdp:Hosted>"
                         "<wsa:EndpointReference><wsa:Address>http://%s:%u/WDP/SCAN</wsa:Address></wsa:EndpointReference>"
                         "<wsdp:Types>wscn:ScanServiceType</wsdp:Types>"
                         "<wsdp:ServiceId>%s</wsdp:ServiceId>"
                       "</wsdp:Hosted>"
                     "</wsdp:Relationship>"
                   "</wsx:MetadataSection>"
                 "</wsx:Metadata>"
               "</soap:Body>"
             "</soap:Envelope>",
             resp_id,
             msg_id[0] ? "<wsa:RelatesTo>" : "",
             msg_id[0] ? msg_id : "",
             msg_id[0] ? "</wsa:RelatesTo>" : "",
             s_ident.manufacturer, s_ident.manufacturer_url,
             s_ident.model_name, s_ident.model_number, s_ident.model_url,
             ip, s_ident.http_port,
             s_ident.friendly_name, s_ident.fw_version, s_ident.serial_number,
             s_ident.uuid,
             ip, s_ident.http_port, s_ident.svc_print_uuid,
             ip, s_ident.http_port, s_ident.svc_scan_uuid);

    free(body);
    httpd_resp_set_type(req, "application/soap+xml; charset=utf-8");
    esp_err_t err = httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
    free(resp);
    return err;
}

static esp_err_t http_stable_wsd_discovery_handler(httpd_req_t *req)
{
    char ip[16];
    copy_ip_safe(ip, sizeof(ip));

    char *body = (char *)malloc(4096);
    char *resp = (char *)malloc(2560);
    if (!body || !resp) {
        free(body);
        free(resp);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory");
    }

    read_full_http_body(req, body, 4096);

    char msg_id[96] = {0};
    extract_xml_text(body, "MessageID", msg_id, sizeof(msg_id));

    char resp_id[64];
    next_uuid(resp_id, sizeof(resp_id));

    uint32_t inst = s_instance_id;
    uint32_t seq = __sync_fetch_and_add(&s_msg_num, 1);

    snprintf(resp, 2560,
             "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
             "<soap:Envelope "
               "xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
               "xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
               "xmlns:wsd=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\" "
               "xmlns:wsdp=\"http://schemas.xmlsoap.org/ws/2006/02/devprof\" "
               "xmlns:wprt=\"http://schemas.microsoft.com/windows/2006/08/wdp/print\">"
               "<soap:Header>"
                 "<wsa:To>http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous</wsa:To>"
                 "<wsa:Action>http://schemas.xmlsoap.org/ws/2005/04/discovery/ProbeMatches</wsa:Action>"
                 "<wsa:MessageID>%s</wsa:MessageID>"
                 "%s%s%s"
                 "<wsd:AppSequence InstanceId=\"%u\" MessageNumber=\"%u\"/>"
               "</soap:Header>"
               "<soap:Body>"
                 "<wsd:ProbeMatches>"
                   "<wsd:ProbeMatch>"
                     "<wsa:EndpointReference><wsa:Address>%s</wsa:Address></wsa:EndpointReference>"
                     "<wsd:Types>wsdp:Device wprt:PrintDeviceType</wsd:Types>"
                     "<wsd:XAddrs>http://%s:%u/WSD/DEVICE</wsd:XAddrs>"
                     "<wsd:MetadataVersion>%u</wsd:MetadataVersion>"
                   "</wsd:ProbeMatch>"
                 "</wsd:ProbeMatches>"
               "</soap:Body>"
             "</soap:Envelope>",
             resp_id,
             msg_id[0] ? "<wsa:RelatesTo>" : "",
             msg_id[0] ? msg_id : "",
             msg_id[0] ? "</wsa:RelatesTo>" : "",
             (unsigned)inst, (unsigned)seq,
             s_ident.uuid, ip, s_ident.http_port, (unsigned)inst);

    free(body);
    httpd_resp_set_type(req, "application/soap+xml; charset=utf-8");
    esp_err_t err = httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
    free(resp);
    return err;
}

static esp_err_t http_wdp_print_handler(httpd_req_t *req)
{
    char *body = (char *)malloc(16384);
    char *resp = (char *)malloc(6144);
    ESP_LOGI(TAG, "URI: %s len=%d", req->uri, req->content_len);
    if (!body || !resp) {
        free(body);
        free(resp);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory");
    }

    read_full_http_body(req, body, 16384);

    char msg_id[96] = {0};
    extract_xml_text(body, "MessageID", msg_id, sizeof(msg_id));

    char resp_id[64];
    next_uuid(resp_id, sizeof(resp_id));

    if (strstr(body, "GetPrinterElements") != NULL) {
        snprintf(resp, 6144,
                 "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                 "<soap:Envelope "
                   "xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
                   "xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
                   "xmlns:wprt=\"http://schemas.microsoft.com/windows/2006/08/wdp/print\">"
                   "<soap:Header>"
                     "<wsa:To>http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous</wsa:To>"
                     "<wsa:Action>http://schemas.microsoft.com/windows/2006/08/wdp/print/GetPrinterElementsResponse</wsa:Action>"
                     "<wsa:MessageID>%s</wsa:MessageID>"
                     "%s%s%s"
                   "</soap:Header>"
                   "<soap:Body>"
                     "<wprt:GetPrinterElementsResponse>"
                       "<wprt:PrinterElements>"
                         "<wprt:Element Name=\"http://schemas.microsoft.com/windows/2006/08/wdp/print/PrinterStatus\">"
                           "<wprt:PrinterStatus>"
                             "<wprt:PrinterState>Idle</wprt:PrinterState>"
                             "<wprt:PrinterStateReasons><wprt:PrinterStateReason>None</wprt:PrinterStateReason></wprt:PrinterStateReasons>"
                           "</wprt:PrinterStatus>"
                         "</wprt:Element>"
                         "<wprt:Element Name=\"http://schemas.microsoft.com/windows/2006/08/wdp/print/PrinterDescription\">"
                           "<wprt:PrinterDescription>"
                             "<wprt:ColorSupported>true</wprt:ColorSupported>"
                             "<wprt:DeviceId>MFG:%s;CMD:ESCPR,PCL,RAW;MDL:%s;CLS:PRINTER;DES:%s;</wprt:DeviceId>"
                           "</wprt:PrinterDescription>"
                         "</wprt:Element>"
                         "<wprt:Element Name=\"http://schemas.microsoft.com/windows/2006/08/wdp/print/PrinterConfiguration\">"
                           "<wprt:PrinterConfiguration>"
                             "<wprt:StorageBase><wprt:Storage><wprt:Name>Black</wprt:Name><wprt:Level>100</wprt:Level></wprt:Storage><wprt:Storage><wprt:Name>Cyan</wprt:Name><wprt:Level>100</wprt:Level></wprt:Storage><wprt:Storage><wprt:Name>Magenta</wprt:Name><wprt:Level>100</wprt:Level></wprt:Storage><wprt:Storage><wprt:Name>Yellow</wprt:Name><wprt:Level>100</wprt:Level></wprt:Storage></wprt:StorageBase>"
                           "</wprt:PrinterConfiguration>"
                         "</wprt:Element>"
                         "<wprt:Element Name=\"http://schemas.microsoft.com/windows/2006/08/wdp/print/DefaultPrintTicket\">"
                           "<wprt:DefaultPrintTicket>"
                             "<wprt:JobDescription><wprt:JobName>WSD Job</wprt:JobName></wprt:JobDescription>"
                             "<wprt:DocumentProcessing><wprt:MediaSizeName>ISO_A4</wprt:MediaSizeName><wprt:NumberUp><wprt:PagesPerSheet>1</wprt:PagesPerSheet></wprt:NumberUp></wprt:DocumentProcessing>"
                           "</wprt:DefaultPrintTicket>"
                         "</wprt:Element>"
                       "</wprt:PrinterElements>"
                     "</wprt:GetPrinterElementsResponse>"
                   "</soap:Body>"
                 "</soap:Envelope>",
                 resp_id,
                 msg_id[0] ? "<wsa:RelatesTo>" : "",
                 msg_id[0] ? msg_id : "",
                 msg_id[0] ? "</wsa:RelatesTo>" : "",
                 s_ident.manufacturer, s_ident.model_name, s_ident.friendly_name);
    } else if (strstr(body, "Subscribe") != NULL || strstr(body, "Renew") != NULL) {
        uint32_t sub_id = __sync_fetch_and_add(&s_sub_num, 1);
        const char *op = (strstr(body, "Renew") != NULL) ? "Renew" : "Subscribe";
        snprintf(resp, 6144,
                 "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                 "<soap:Envelope "
                   "xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
                   "xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
                   "xmlns:wse=\"http://schemas.xmlsoap.org/ws/2004/08/eventing\">"
                   "<soap:Header>"
                     "<wsa:To>http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous</wsa:To>"
                     "<wsa:Action>http://schemas.xmlsoap.org/ws/2004/08/eventing/%sResponse</wsa:Action>"
                     "<wsa:MessageID>%s</wsa:MessageID>"
                     "%s%s%s"
                   "</soap:Header>"
                   "<soap:Body>"
                     "<wse:%sResponse>"
                       "<wse:SubscriptionManager>"
                         "<wsa:Address>urn:uuid:cfe92100-67c4-11d4-a45f-64c6d22e%04x</wsa:Address>"
                       "</wse:SubscriptionManager>"
                       "<wse:Expires>PT3600S</wse:Expires>"
                     "</wse:%sResponse>"
                   "</soap:Body>"
                 "</soap:Envelope>",
                 op, resp_id,
                 msg_id[0] ? "<wsa:RelatesTo>" : "",
                 msg_id[0] ? msg_id : "",
                 msg_id[0] ? "</wsa:RelatesTo>" : "",
                 op, (unsigned)(sub_id & 0xFFFF), op);
    } else if (strstr(body, "Unsubscribe") != NULL) {
        snprintf(resp, 6144,
                 "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                 "<soap:Envelope "
                   "xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
                   "xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
                   "xmlns:wse=\"http://schemas.xmlsoap.org/ws/2004/08/eventing\">"
                   "<soap:Header>"
                     "<wsa:To>http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous</wsa:To>"
                     "<wsa:Action>http://schemas.xmlsoap.org/ws/2004/08/eventing/UnsubscribeResponse</wsa:Action>"
                     "<wsa:MessageID>%s</wsa:MessageID>"
                     "%s%s%s"
                   "</soap:Header>"
                   "<soap:Body><wse:UnsubscribeResponse/></soap:Body>"
                 "</soap:Envelope>",
                 resp_id,
                 msg_id[0] ? "<wsa:RelatesTo>" : "",
                 msg_id[0] ? msg_id : "",
                 msg_id[0] ? "</wsa:RelatesTo>" : "");
    } else if (strstr(body, "GetActiveJobs") != NULL) {
        snprintf(resp, 6144,
                 "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                 "<soap:Envelope "
                   "xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
                   "xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
                   "xmlns:wprt=\"http://schemas.microsoft.com/windows/2006/08/wdp/print\">"
                   "<soap:Header>"
                     "<wsa:To>http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous</wsa:To>"
                     "<wsa:Action>http://schemas.microsoft.com/windows/2006/08/wdp/print/GetActiveJobsResponse</wsa:Action>"
                     "<wsa:MessageID>%s</wsa:MessageID>"
                     "%s%s%s"
                   "</soap:Header>"
                   "<soap:Body><wprt:GetActiveJobsResponse><wprt:ActiveJobs/></wprt:GetActiveJobsResponse></soap:Body>"
                 "</soap:Envelope>",
                 resp_id,
                 msg_id[0] ? "<wsa:RelatesTo>" : "",
                 msg_id[0] ? msg_id : "",
                 msg_id[0] ? "</wsa:RelatesTo>" : "");
    } else {
        free(body);
        free(resp);
        httpd_resp_set_status(req, "202 Accepted");
        return httpd_resp_send(req, "", 0);
    }

    free(body);
    httpd_resp_set_type(req, "application/soap+xml; charset=utf-8");
    esp_err_t err = httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
    free(resp);
    return err;
}

static esp_err_t http_wdp_scan_handler(httpd_req_t *req)
{
    char *body = (char *)malloc(8192);
    char *resp = (char *)malloc(4096);
    if (!body || !resp) {
        free(body);
        free(resp);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory");
    }

    read_full_http_body(req, body, 8192);

    char msg_id[96] = {0};
    extract_xml_text(body, "MessageID", msg_id, sizeof(msg_id));

    char resp_id[64];
    next_uuid(resp_id, sizeof(resp_id));

    if (strstr(body, "GetScannerElements") != NULL) {
        snprintf(resp, 4096,
                 "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                 "<soap:Envelope "
                   "xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
                   "xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
                   "xmlns:wscn=\"http://schemas.microsoft.com/windows/2006/08/wdp/scan\">"
                   "<soap:Header>"
                     "<wsa:To>http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous</wsa:To>"
                     "<wsa:Action>http://schemas.microsoft.com/windows/2006/08/wdp/scan/GetScannerElementsResponse</wsa:Action>"
                     "<wsa:MessageID>%s</wsa:MessageID>"
                     "%s%s%s"
                   "</soap:Header>"
                   "<soap:Body>"
                     "<wscn:GetScannerElementsResponse>"
                       "<wscn:ScannerElements>"
                         "<wscn:Element Name=\"http://schemas.microsoft.com/windows/2006/08/wdp/scan/ScannerStatus\">"
                           "<wscn:ScannerStatus><wscn:ScannerState>Idle</wscn:ScannerState></wscn:ScannerStatus>"
                         "</wscn:Element>"
                         "<wscn:Element Name=\"http://schemas.microsoft.com/windows/2006/08/wdp/scan/ScannerDescription\">"
                           "<wscn:ScannerDescription><wscn:ScannerName>%s</wscn:ScannerName></wscn:ScannerDescription>"
                         "</wscn:Element>"
                       "</wscn:ScannerElements>"
                     "</wscn:GetScannerElementsResponse>"
                   "</soap:Body>"
                 "</soap:Envelope>",
                 resp_id,
                 msg_id[0] ? "<wsa:RelatesTo>" : "",
                 msg_id[0] ? msg_id : "",
                 msg_id[0] ? "</wsa:RelatesTo>" : "",
                 s_ident.friendly_name);
    } else if (strstr(body, "Subscribe") != NULL || strstr(body, "Renew") != NULL) {
        uint32_t sub_id = __sync_fetch_and_add(&s_sub_num, 1);
        const char *op = (strstr(body, "Renew") != NULL) ? "Renew" : "Subscribe";
        snprintf(resp, 4096,
                 "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                 "<soap:Envelope "
                   "xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
                   "xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
                   "xmlns:wse=\"http://schemas.xmlsoap.org/ws/2004/08/eventing\">"
                   "<soap:Header>"
                     "<wsa:To>http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous</wsa:To>"
                     "<wsa:Action>http://schemas.xmlsoap.org/ws/2004/08/eventing/%sResponse</wsa:Action>"
                     "<wsa:MessageID>%s</wsa:MessageID>"
                     "%s%s%s"
                   "</soap:Header>"
                   "<soap:Body>"
                     "<wse:%sResponse>"
                       "<wse:SubscriptionManager><wsa:Address>urn:uuid:cfe92100-67c4-11d4-a45f-64c6d22e%04x</wsa:Address></wse:SubscriptionManager>"
                       "<wse:Expires>PT3600S</wse:Expires>"
                     "</wse:%sResponse>"
                   "</soap:Body>"
                 "</soap:Envelope>",
                 op, resp_id,
                 msg_id[0] ? "<wsa:RelatesTo>" : "",
                 msg_id[0] ? msg_id : "",
                 msg_id[0] ? "</wsa:RelatesTo>" : "",
                 op, (unsigned)(sub_id & 0xFFFF), op);
    } else {
        free(body);
        free(resp);
        httpd_resp_set_status(req, "202 Accepted");
        return httpd_resp_send(req, "", 0);
    }

    free(body);
    httpd_resp_set_type(req, "application/soap+xml; charset=utf-8");
    esp_err_t err = httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
    free(resp);
    return err;
}

static esp_err_t http_upnp_desc_handler(httpd_req_t *req)
{
    char ip[16];
    copy_ip_safe(ip, sizeof(ip));

    char *xml = (char *)malloc(2048);
    if (!xml) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory");
    }

    snprintf(xml, 2048,
             "<?xml version=\"1.0\"?>"
             "<root xmlns=\"urn:schemas-upnp-org:device-1-0\">"
               "<specVersion><major>1</major><minor>0</minor></specVersion>"
               "<URLBase>http://%s:%u/</URLBase>"
               "<device>"
                 "<deviceType>urn:schemas-upnp-org:device:Printer:1</deviceType>"
                 "<friendlyName>%s</friendlyName>"
                 "<manufacturer>%s</manufacturer>"
                 "<manufacturerURL>%s</manufacturerURL>"
                 "<modelName>%s</modelName>"
                 "<modelNumber>%s</modelNumber>"
                 "<modelURL>%s</modelURL>"
                 "<serialNumber>%s</serialNumber>"
                 "<UDN>uuid:%s</UDN>"
                 "<presentationURL>http://%s:%u/PRESENTATION/BONJOUR</presentationURL>"
               "</device>"
             "</root>",
             ip, s_ident.http_port,
             s_ident.friendly_name, s_ident.manufacturer, s_ident.manufacturer_url,
             s_ident.model_name, s_ident.model_number, s_ident.model_url,
             s_ident.serial_number, s_ident.uuid_raw,
             ip, s_ident.http_port);

    httpd_resp_set_type(req, "text/xml; charset=utf-8");
    esp_err_t err = httpd_resp_send(req, xml, HTTPD_RESP_USE_STRLEN);
    free(xml);
    return err;
}



static void start_internal_http_server(void)
{
#if (HTTP_ENABLE == 1) && (WSD_ENABLE || UPNP_ENABLE)
    if (s_http_server != NULL) {
        return;
    }

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    cfg.server_port = s_ident.http_port;
    cfg.stack_size = 8192;
    cfg.lru_purge_enable = true;

    if (httpd_start(&s_http_server, &cfg) == ESP_OK) {
#if WSD_ENABLE
        httpd_uri_t u_stable_wsd = { .uri = "/StableWSDiscoveryEndpoint/schemas-xmlsoap-org_ws_2005_04_discovery", .method = HTTP_POST, .handler = http_stable_wsd_discovery_handler };
        httpd_uri_t u_root = { .uri = "/", .method = HTTP_GET, .handler = http_root_or_info_handler };
        httpd_uri_t u_pres = { .uri = "/PRESENTATION/BONJOUR", .method = HTTP_GET, .handler = http_root_or_info_handler };
        httpd_uri_t u_desc = { .uri = "/description.xml", .method = HTTP_GET, .handler = http_upnp_desc_handler };
        httpd_uri_t u_wsd_get = { .uri = "/WSD/DEVICE", .method = HTTP_GET, .handler = http_wsd_device_handler };
        httpd_uri_t u_wsd_post = { .uri = "/WSD/DEVICE", .method = HTTP_POST, .handler = http_wsd_device_handler };
        httpd_uri_t u_wdp_print = { .uri = "/WDP/PRINT", .method = HTTP_POST, .handler = http_wdp_print_handler };
        httpd_uri_t u_wdp_scan = { .uri = "/WDP/SCAN", .method = HTTP_POST, .handler = http_wdp_scan_handler };
        // httpd_uri_t u_upnp = { .uri = "/upnp/desc.xml", .method = HTTP_GET, .handler = http_upnp_desc_handler };
        httpd_uri_t u_catchall_get = { .uri = "/*", .method = HTTP_GET, .handler = http_fallback_catchall_handler };
        httpd_uri_t u_catchall_post = { .uri = "/*", .method = HTTP_POST, .handler = http_fallback_catchall_handler };
        httpd_register_uri_handler(s_http_server, &u_stable_wsd);
        httpd_register_uri_handler(s_http_server, &u_root);
        httpd_register_uri_handler(s_http_server, &u_pres);
        httpd_register_uri_handler(s_http_server, &u_desc);
        httpd_register_uri_handler(s_http_server, &u_wsd_get);
        httpd_register_uri_handler(s_http_server, &u_wsd_post);
        httpd_register_uri_handler(s_http_server, &u_wdp_print);
        httpd_register_uri_handler(s_http_server, &u_wdp_scan);
        // httpd_register_uri_handler(s_http_server, &u_upnp);
#endif
#if UPNP_ENABLE
        httpd_uri_t u_upnp = { .uri = "/upnp/desc.xml", .method = HTTP_GET, .handler = http_upnp_desc_handler };
        httpd_register_uri_handler(s_http_server, &u_upnp);
#endif
        httpd_register_uri_handler(s_http_server, &u_catchall_get);
        httpd_register_uri_handler(s_http_server, &u_catchall_post);

        ESP_LOGI(TAG, "Внутрішній HTTP-сервер запущено на порту %u", s_ident.http_port);
    }
#endif
}

/* ================= mDNS ================= */
static void start_mdns_service(void)
{
#if MDNS_ENABLE
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_init помилка: %s", esp_err_to_name(err));
        return;
    }

    mdns_hostname_set(s_ident.hostname);
    mdns_instance_name_set(s_ident.friendly_name);

    char admin_url[96];
    snprintf(admin_url, sizeof(admin_url), "http://%s.local.:%u/PRESENTATION/BONJOUR",
             s_ident.hostname, s_ident.http_port);

    mdns_txt_item_t txt_common[] = {
        { "ty", s_ident.model_name },
        { "note", s_ident.friendly_name },
        { "uuid", s_ident.uuid_raw },
        { "adminurl", admin_url },
    };

    mdns_service_add(s_ident.friendly_name, "_http", "_tcp", s_ident.http_port, txt_common, 4);
    mdns_service_add(s_ident.friendly_name, "_printer", "_tcp", s_ident.tcp9100_port, txt_common, 4);
#if TCP9100_ENABLE
    mdns_service_add(s_ident.friendly_name, "_pdl-datastream", "_tcp", s_ident.tcp9100_port, txt_common, 4);
#endif

    ESP_LOGI(TAG, "mDNS запущено: %s.local (%s)", s_ident.hostname, s_ident.friendly_name);
#endif
}

/* ================= WS-Discovery (3702/UDP) ================= */
static void send_wsd_announcement(int sock, bool is_bye)
{
    char ip[16];
    copy_ip_safe(ip, sizeof(ip));

    char msg_id[64];
    next_uuid(msg_id, sizeof(msg_id));

    uint32_t inst = s_instance_id;
    uint32_t seq = __sync_fetch_and_add(&s_msg_num, 1);

    char *pkt = (char *)malloc(2048);
    if (!pkt) {
        return;
    }

    if (!is_bye) {
        snprintf(pkt, 2048,
                 "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                 "<soap:Envelope "
                   "xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
                   "xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
                   "xmlns:wsd=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\" "
                   "xmlns:wsdp=\"http://schemas.xmlsoap.org/ws/2006/02/devprof\" "
                   "xmlns:wprt=\"http://schemas.microsoft.com/windows/2006/08/wdp/print\">"
                   "<soap:Header>"
                     "<wsa:To>urn:schemas-xmlsoap-org:ws:2005:04:discovery</wsa:To>"
                     "<wsa:Action>http://schemas.xmlsoap.org/ws/2005/04/discovery/Hello</wsa:Action>"
                     "<wsa:MessageID>%s</wsa:MessageID>"
                     "<wsd:AppSequence InstanceId=\"%u\" MessageNumber=\"%u\"/>"
                   "</soap:Header>"
                   "<soap:Body>"
                     "<wsd:Hello>"
                       "<wsa:EndpointReference><wsa:Address>%s</wsa:Address></wsa:EndpointReference>"
                       "<wsd:Types>wsdp:Device wprt:PrintDeviceType</wsd:Types>"
                       "<wsd:XAddrs>http://%s:%u/WSD/DEVICE</wsd:XAddrs>"
                       "<wsd:MetadataVersion>%u</wsd:MetadataVersion>"
                     "</wsd:Hello>"
                   "</soap:Body>"
                 "</soap:Envelope>",
                 msg_id, (unsigned)inst, (unsigned)seq,
                 s_ident.uuid, ip, s_ident.http_port, (unsigned)inst);
    } else {
        snprintf(pkt, 2048,
                 "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                 "<soap:Envelope "
                   "xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
                   "xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
                   "xmlns:wsd=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\">"
                   "<soap:Header>"
                     "<wsa:To>urn:schemas-xmlsoap-org:ws:2005:04:discovery</wsa:To>"
                     "<wsa:Action>http://schemas.xmlsoap.org/ws/2005/04/discovery/Bye</wsa:Action>"
                     "<wsa:MessageID>%s</wsa:MessageID>"
                     "<wsd:AppSequence InstanceId=\"%u\" MessageNumber=\"%u\"/>"
                   "</soap:Header>"
                   "<soap:Body>"
                     "<wsd:Bye>"
                       "<wsa:EndpointReference><wsa:Address>%s</wsa:Address></wsa:EndpointReference>"
                     "</wsd:Bye>"
                   "</soap:Body>"
                 "</soap:Envelope>",
                 msg_id, (unsigned)inst, (unsigned)seq, s_ident.uuid);
    }

    struct sockaddr_in mcast = {
        .sin_family = AF_INET,
        .sin_port = htons(s_ident.wsd_port),
        .sin_addr.s_addr = inet_addr("239.255.255.250"),
    };
    sendto(sock, pkt, strlen(pkt), 0, (struct sockaddr *)&mcast, sizeof(mcast));
    free(pkt);
}

static void wsd_discovery_task(void *arg)
{
    (void)arg;
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        vTaskDelete(NULL);
        return;
    }

    int reuse = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(s_ident.wsd_port),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    bind(sock, (struct sockaddr *)&addr, sizeof(addr));

    struct ip_mreq mreq = {
        .imr_multiaddr.s_addr = inet_addr("239.255.255.250"),
        .imr_interface.s_addr = htonl(INADDR_ANY),
    };
    setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));

    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    char *rx = (char *)malloc(2048);
    char *tx = (char *)malloc(2560);
    if (!rx || !tx) {
        free(rx);
        free(tx);
        close(sock);
        vTaskDelete(NULL);
        return;
    }

    send_wsd_announcement(sock, false);

    while (s_running) {
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        int len = recvfrom(sock, rx, 2047, 0, (struct sockaddr *)&from, &from_len);
        if (len <= 0) {
            continue;
        }
        rx[len] = '\0';

        bool is_probe = (strstr(rx, "Probe") != NULL && strstr(rx, "ProbeMatches") == NULL);
        bool is_resolve = (strstr(rx, "Resolve") != NULL && strstr(rx, "ResolveMatches") == NULL);
        if (!is_probe && !is_resolve) {
            continue;
        }

        char msg_id[96] = {0};
        extract_xml_text(rx, "MessageID", msg_id, sizeof(msg_id));

        char resp_id[64];
        next_uuid(resp_id, sizeof(resp_id));

        char ip[16];
        copy_ip_safe(ip, sizeof(ip));
        uint32_t inst = s_instance_id;
        uint32_t seq = __sync_fetch_and_add(&s_msg_num, 1);

        if (is_probe) {
            snprintf(tx, 2560,
                     "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                     "<soap:Envelope "
                       "xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
                       "xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
                       "xmlns:wsd=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\" "
                       "xmlns:wsdp=\"http://schemas.xmlsoap.org/ws/2006/02/devprof\" "
                       "xmlns:wprt=\"http://schemas.microsoft.com/windows/2006/08/wdp/print\">"
                       "<soap:Header>"
                         "<wsa:To>http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous</wsa:To>"
                         "<wsa:Action>http://schemas.xmlsoap.org/ws/2005/04/discovery/ProbeMatches</wsa:Action>"
                         "<wsa:MessageID>%s</wsa:MessageID>"
                         "%s%s%s"
                         "<wsd:AppSequence InstanceId=\"%u\" MessageNumber=\"%u\"/>"
                       "</soap:Header>"
                       "<soap:Body>"
                         "<wsd:ProbeMatches>"
                           "<wsd:ProbeMatch>"
                             "<wsa:EndpointReference><wsa:Address>%s</wsa:Address></wsa:EndpointReference>"
                             "<wsd:Types>wsdp:Device wprt:PrintDeviceType</wsd:Types>"
                             "<wsd:XAddrs>http://%s:%u/WSD/DEVICE</wsd:XAddrs>"
                             "<wsd:MetadataVersion>%u</wsd:MetadataVersion>"
                           "</wsd:ProbeMatch>"
                         "</wsd:ProbeMatches>"
                       "</soap:Body>"
                     "</soap:Envelope>",
                     resp_id,
                     msg_id[0] ? "<wsa:RelatesTo>" : "",
                     msg_id[0] ? msg_id : "",
                     msg_id[0] ? "</wsa:RelatesTo>" : "",
                     (unsigned)inst, (unsigned)seq,
                     s_ident.uuid, ip, s_ident.http_port, (unsigned)inst);
        } else {
            snprintf(tx, 2560,
                     "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                     "<soap:Envelope "
                       "xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
                       "xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
                       "xmlns:wsd=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\" "
                       "xmlns:wsdp=\"http://schemas.xmlsoap.org/ws/2006/02/devprof\" "
                       "xmlns:wprt=\"http://schemas.microsoft.com/windows/2006/08/wdp/print\">"
                       "<soap:Header>"
                         "<wsa:To>http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous</wsa:To>"
                         "<wsa:Action>http://schemas.xmlsoap.org/ws/2005/04/discovery/ResolveMatches</wsa:Action>"
                         "<wsa:MessageID>%s</wsa:MessageID>"
                         "%s%s%s"
                         "<wsd:AppSequence InstanceId=\"%u\" MessageNumber=\"%u\"/>"
                       "</soap:Header>"
                       "<soap:Body>"
                         "<wsd:ResolveMatches>"
                           "<wsd:ResolveMatch>"
                             "<wsa:EndpointReference><wsa:Address>%s</wsa:Address></wsa:EndpointReference>"
                             "<wsd:Types>wsdp:Device wprt:PrintDeviceType</wsd:Types>"
                             "<wsd:XAddrs>http://%s:%u/WSD/DEVICE</wsd:XAddrs>"
                             "<wsd:MetadataVersion>%u</wsd:MetadataVersion>"
                           "</wsd:ResolveMatch>"
                         "</wsd:ResolveMatches>"
                       "</soap:Body>"
                     "</soap:Envelope>",
                     resp_id,
                     msg_id[0] ? "<wsa:RelatesTo>" : "",
                     msg_id[0] ? msg_id : "",
                     msg_id[0] ? "</wsa:RelatesTo>" : "",
                     (unsigned)inst, (unsigned)seq,
                     s_ident.uuid, ip, s_ident.http_port, (unsigned)inst);
        }

        sendto(sock, tx, strlen(tx), 0, (struct sockaddr *)&from, from_len);
    }

    send_wsd_announcement(sock, true);
    free(rx);
    free(tx);
    close(sock);
    vTaskDelete(NULL);
}

/* ================= SSDP / UPnP (1900/UDP) ================= */
static void upnp_ssdp_task(void *arg)
{
    (void)arg;
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        vTaskDelete(NULL);
        return;
    }

    int reuse = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(s_ident.ssdp_port),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    bind(sock, (struct sockaddr *)&addr, sizeof(addr));

    struct ip_mreq mreq = {
        .imr_multiaddr.s_addr = inet_addr("239.255.255.250"),
        .imr_interface.s_addr = htonl(INADDR_ANY),
    };
    setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));

    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    char *rx = (char *)malloc(1024);
    char *tx = (char *)malloc(768);
    if (!rx || !tx) {
        free(rx);
        free(tx);
        close(sock);
        vTaskDelete(NULL);
        return;
    }

    while (s_running) {
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        int len = recvfrom(sock, rx, 1023, 0, (struct sockaddr *)&from, &from_len);
        if (len <= 0) {
            continue;
        }
        rx[len] = '\0';

        if (strstr(rx, "M-SEARCH") == NULL) {
            continue;
        }

        char ip[16];
        copy_ip_safe(ip, sizeof(ip));

        const char *st = "upnp:rootdevice";
        char usn[128];
        snprintf(usn, sizeof(usn), "uuid:%s::upnp:rootdevice", s_ident.uuid_raw);

        if (strstr(rx, "urn:schemas-upnp-org:device:Printer:1") != NULL) {
            st = "urn:schemas-upnp-org:device:Printer:1";
            snprintf(usn, sizeof(usn), "uuid:%s::urn:schemas-upnp-org:device:Printer:1", s_ident.uuid_raw);
        } else if (strstr(rx, s_ident.uuid_raw) != NULL) {
            st = s_ident.uuid;
            snprintf(usn, sizeof(usn), "uuid:%s", s_ident.uuid_raw);
        }

        snprintf(tx, 768,
                 "HTTP/1.1 200 OK\r\n"
                 "CACHE-CONTROL: max-age=1800\r\n"
                 "EXT:\r\n"
                 "LOCATION: http://%s:%u/upnp/desc.xml\r\n"
                 "SERVER: EPSON_Linux UPnP/1.0 Epson UPnP SDK/1.0\r\n"
                 "ST: %s\r\n"
                 "USN: %s\r\n\r\n",
                 ip, s_ident.http_port, st, usn);

        sendto(sock, tx, strlen(tx), 0, (struct sockaddr *)&from, from_len);
    }

    free(rx);
    free(tx);
    close(sock);
    vTaskDelete(NULL);
}

/* ================= Публічний API ================= */
bool device_stack_init(const char *current_ip, tcp9100_data_cb_t data_cb, void *user_ctx)
{
    if (s_state_mutex == NULL) {
        s_state_mutex = xSemaphoreCreateMutex();
    }
    if (current_ip && current_ip[0] != '\0') {
        snprintf(s_ident.ip_str, sizeof(s_ident.ip_str), "%s", current_ip);
    }

    s_data_cb = data_cb;
    s_data_ctx = user_ctx;
    s_running = true;

    start_internal_http_server();
    start_mdns_service();

#if WSD_ENABLE
    xTaskCreate(wsd_discovery_task, "wsd_disc", 4096, NULL, 5, NULL);
#endif
#if UPNP_ENABLE
    xTaskCreate(upnp_ssdp_task, "upnp_ssdp", 4096, NULL, 5, NULL);
#endif
#if TCP9100_ENABLE
    xTaskCreate(tcp9100_task, "tcp9100", 4096, NULL, 5, NULL);
#endif
    start_snmp_161_responder();
    return true;
}

void device_stack_set_data_handler(tcp9100_data_cb_t data_cb, void *user_ctx)
{
    if (s_state_mutex && xSemaphoreTake(s_state_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        s_data_cb = data_cb;
        s_data_ctx = user_ctx;
        xSemaphoreGive(s_state_mutex);
    }
}

void device_stack_notify_ip_changed(const char *new_ip)
{
    if (!new_ip || new_ip[0] == '\0') {
        return;
    }
    if (s_state_mutex && xSemaphoreTake(s_state_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        snprintf(s_ident.ip_str, sizeof(s_ident.ip_str), "%s", new_ip);
        xSemaphoreGive(s_state_mutex);
    }
    __sync_fetch_and_add(&s_instance_id, 1);
#if MDNS_ENABLE
    mdns_hostname_set(s_ident.hostname);
#endif
}

const dev_identity_t *device_stack_get_identity(void)
{
    return &s_ident;
}

void device_stack_stop(void)
{
    s_running = false;
    vTaskDelay(pdMS_TO_TICKS(1100));
    if (s_http_server != NULL) {
        httpd_stop(s_http_server);
        s_http_server = NULL;
    }
#if MDNS_ENABLE
    mdns_free();
#endif
}