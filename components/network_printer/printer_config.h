#ifndef __PRINTER_CONFIG_H__
#define __PRINTER_CONFIG_H__


/* ============================================================ */
/* SERVICE ENABLE */
#define MDNS_ENABLE 1
#define UPNP_ENABLE 0
#define WSD_ENABLE 0

/* ============================================================ */
/* COMMON DEVICE SETTINGS */
#define DEVICE_NAME "HPGL Plotter / GRBL Bridge" // "HP 7475A Network Plotter"
// #define MANUFACTURER "Custom-built"  // "Home made"
// #define MODEL_NAME "GRBL/HPGL Plotter"           // "HP 7475A"
#define MANUFACTURER "Generic"  // "Generic"
#define MODEL_NAME "Raw Queue"           // "Raw Queue"
#define MODEL_NUMBER "GRBL/HPGL-v01"
#define SERIAL_NUMBER "ESP32-000001"
#define FIRMWARE_VERSION "1.0.0"
#define DEVICE_CATEGORY "Printers"
#define DEVICE_INFO "HP-GL plotter. RAW print data is accepted on TCP port 9100 and GRBL G-code commands on TCP port 9101. HTTP web interface on port 80."
// #define IEEE1284_DEVICE_ID "MANUFACTURER:" MANUFACTURER ";MODEL:" MODEL_NAME ";COMMAND SET:HPGL;COMMENT:" DEVICE_INFO ";"
#define IEEE1284_DEVICE_ID "MFG:" MANUFACTURER ";MDL:" MODEL_NAME ";CMD:HPGL;CLS:PRINTER;DES:" DEVICE_INFO ";"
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
#define MDNS_GRBL_PROTOCOL "grbl"
#define MDNS_GRBL_FORMATS      ".nc,.gcode,.grbl"

/* ============================================================ */
/* UPnP / SSDP SETTINGS */
#define UPNP_UUID "uuid:7475a000-0000-4000-8000-000000007476"
#define UPNP_DEVICE_TYPE "urn:schemas-upnp-org:device:Printer:1"
// #define UPNP_DEVICE_TYPE "urn:schemas-upnp-org:device:Basic:1"
#define UPNP_PRINT_SERVICE_TYPE "urn:schemas-upnp-org:service:PrintBasic:1"
// <device>
//     <deviceType>urn:schemas-upnp-org:device:Printer:1</deviceType>
//     <friendlyName>HPGL Plotter / GRBL Bridge</friendlyName>
//     <manufacturer>Custom-built</manufacturer>
//     <modelName>GRBL/HPGL Plotter</modelName>
//     <modelNumber>GRBL/HPGL-v01</modelNumber>
//     <serialNumber>ESP32-000001</serialNumber>
//     <UDN>uuid:7475a000-0000-4000-8000-000000007476</UDN>
//     <presentationURL>http://plotter.local/</presentationURL>
// </device>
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

/* ============================================================ */
/* UPnP PRINT BASIC SETTINGS */

#define UPNP_STATE_IDLE       0
#define UPNP_STATE_PROCESSING 1
#define UPNP_STATE_STOPPED    2

/* Вибір стану принтера */
#define UPNP_PRINTER_STATE UPNP_STATE_PROCESSING


#ifdef __cplusplus
extern "C" {
#endif


#ifdef __cplusplus
}
#endif

#endif // __PRINTER_CONFIG_H__
