#ifndef DEVICE_STACK_H
#define DEVICE_STACK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* --- Керування сервісами (0 = вимкнено, 1 = увімкнено) --- */
#define HTTP_ENABLE          1
#define MDNS_ENABLE          1
#define UPNP_ENABLE          1
#define WSD_ENABLE           1
#define TCP9100_ENABLE       1

/* --- Режим TCP 9100: 1 = вивід у монітор, 0 = передача в обробник --- */
#define TCP9100_MONITOR_MODE 1

/* --- Мережеві порти --- */
#define DEV_HTTP_PORT        80
#define DEV_WSD_PORT         3702
#define DEV_SSDP_PORT        1900
#define DEV_MDNS_PORT        5353
#define DEV_TCP9100_PORT     9100
#define SNMP_PORT            161
#define SNMP_MAX_PKT         512

/* --- Ідентифікатори пристрою (як у дампі EPSON L3260 Series) --- */
#define DEV_UUID             "urn:uuid:cfe92100-67c4-11d4-a45f-64c6d22e0d87"
#define DEV_UUID_RAW         "cfe92100-67c4-11d4-a45f-64c6d22e0d87"
#define DEV_SVC_PRINT_UUID   "urn:uuid:cfe92100-67c4-11d4-a45f-64c6d22e0001"
#define DEV_SVC_SCAN_UUID    "urn:uuid:cfe92100-67c4-11d4-a45f-64c6d22e0002"

#define DEV_MANUFACTURER     "PEN PLOTTER"
#define DEV_MANUFACTURER_URL "rkryzhanovskyi@gmail.com"
#define DEV_MODEL_NAME       "ESP32 Plotter"
#define DEV_MODEL_NUMBER     "ESP32 Plotter"
#define DEV_MODEL_URL        "+380963756925"
#define DEV_FRIENDLY_NAME    "ESP32 Plotter"
#define DEV_SERIAL_NUMBER    "KRI00001UA"
#define DEV_FW_VERSION       "00.0001"
#define DEV_HOSTNAME         "ploter"
#define DEV_IP_DEFAULT       "192.168.0.49"
#define DEV_MAC_DEFAULT      "64:C6:D2:2E:0D:87"

typedef struct {
    char uuid[64];
    char uuid_raw[40];
    char svc_print_uuid[64];
    char svc_scan_uuid[64];
    char manufacturer[32];
    char manufacturer_url[64];
    char model_name[32];
    char model_number[32];
    char model_url[64];
    char friendly_name[64];
    char serial_number[32];
    char fw_version[32];
    char hostname[32];
    char ip_str[16];
    char mac_str[18];
    uint16_t http_port;
    uint16_t wsd_port;
    uint16_t ssdp_port;
    uint16_t mdns_port;
    uint16_t tcp9100_port;
} dev_identity_t;

typedef void (*tcp9100_data_cb_t)(const uint8_t *data, size_t len, void *user_ctx);

bool device_stack_init(const char *current_ip, tcp9100_data_cb_t data_cb, void *user_ctx);
void device_stack_set_data_handler(tcp9100_data_cb_t data_cb, void *user_ctx);
void device_stack_notify_ip_changed(const char *new_ip);
const dev_identity_t *device_stack_get_identity(void);
void device_stack_stop(void);
void start_snmp_161_responder(void);

#endif /* DEVICE_STACK_H */