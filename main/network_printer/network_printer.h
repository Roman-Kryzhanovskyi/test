#ifndef __WSD_PRINTER_H__
#define __WSD_PRINTER_H__

#include <stdbool.h>
#include "esp_log.h"
#include "esp_err.h"
#include "esp_netif.h"
#include "lwip/sockets.h"
#include "esp_http_server.h"

/* ============================================================ */
/* SERVICE ENABLE */
#define MDNS_ENABLE 0
#define UPNP_ENABLE 1
#define WSD_ENABLE 0

/* ============================================================ */
/* COMMON DEVICE SETTINGS */
#define DEVICE_NAME "HPGL Plotter / GRBL Bridge" // "HP 7475A Network Plotter"
#define MANUFACTURER "Network Plotter"  // "Hewlett-Packard"
#define MODEL_NAME "ESP32 HPGL Plotter"           // "HP 7475A"
#define MODEL_NUMBER "GRBL/HPGL-v01"
#define SERIAL_NUMBER "ESP32-000001"
#define FIRMWARE_VERSION "1.0.0"
#define DEVICE_CATEGORY "Printers"
#define DEVICE_INFO "HP-GL plotter. RAW print data is accepted on TCP port 9100."
#define PRINTER_DEVICE_ID "MFG:Hewlett-Packard;MDL:HP 7475A;CMD:HPGL;CLS:PRINTER;"
#define UPNP_DEVICE_ID "MANUFACTURER:Network Plotter;MODEL:ESP32 HPGL Plotter;COMMAND SET:HPGL;"
#define PRINTER_LOCATION ""
#define PRINT_PORT 9100
#define GRBL_PORT 9101
#define HTTP_PORT 80
#define MCAST_IP "239.255.255.250"
#define HTTP_BUFFER_SIZE 8192
#define RX_BUFFER_SIZE 2048
#define TX_BUFFER_SIZE 2048

/* ============================================================ */
/* mDNS SETTINGS */
#define MDNS_HOSTNAME "plotter"
#define MDNS_SERVICE_PROTO "_tcp"
#define MDNS_PRINTER_SERVICE_TYPE "_pdl-datastream"
#define MDNS_PRINTER_PDL_VALUE "application/vnd.hp-HPGL"
#define MDNS_GRBL_SERVICE_TYPE "_grbl"
#define MDNS_GRBL_PDL_VALUE "application/vnd.hp-HPGL"
#define UART_FORMAT     "115200-8N1"

/* ============================================================ */
/* UPnP / SSDP SETTINGS */
#define UPNP_PORT 1900
#define UPNP_UUID "uuid:7475a000-0000-4000-8000-000000007476"
#define UPNP_DEVICE_TYPE "urn:schemas-upnp-org:device:Printer:1"
#define UPNP_DEVICE_XML_PATH "/upnp/device.xml"
#define UPNP_MAX_AGE_SECONDS 1800
#define UPNP_XML_BUFFER_SIZE 1024
#define UPNP_TASK_STACK_SIZE 4096
#define UPNP_TASK_PRIORITY 4

/* ============================================================ */
/* WSD SETTINGS */
#define WSD_PORT 3702
#define WSD_ENDPOINT_UUID "urn:uuid:7475a000-0000-4000-8000-000000007475"
#define WSD_HTTP_PATH "/StableWSDiscoveryEndpoint/schemas-xmlsoap-org_ws_2005_04_discovery"
#define WSD_PRINT_HTTP_PATH "/StableWSDiscoveryEndpoint/print"
#define WSD_SERVICE_ID "urn:uuid:7475a000-0000-4000-8000-000000007477"
#define WSD_TASK_STACK_SIZE 4096
#define WSD_TASK_PRIORITY 4

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t wsd_printer_start(void);
esp_err_t wsd_printer_upnp_register_http_handlers(httpd_handle_t server);

esp_err_t wsd_printer_mdns_start(void);
esp_err_t wsd_printer_upnp_start(void);
esp_err_t wsd_printer_wsd_start(void);

#ifdef __cplusplus
}
#endif

#endif // __WSD_PRINTER_H__
