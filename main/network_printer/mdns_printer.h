#ifndef MDNS_PRINTER_H
#define MDNS_PRINTER_H

#include "esp_err.h"
#include "printer_config.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t mdns_printer_start(void);

#ifdef __cplusplus
}
#endif

#endif /* MDNS_PRINTER_H */
