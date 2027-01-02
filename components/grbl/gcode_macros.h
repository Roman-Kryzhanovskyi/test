#ifndef GCODE_MACROS_H
#define GCODE_MACROS_H

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define GCODE_MACRO_COUNT 12
#define GCODE_MACRO_CODE_SIZE 12
#define GCODE_MACRO_BODY_SIZE 384

typedef struct {
    char code[GCODE_MACRO_CODE_SIZE];
    char body[GCODE_MACRO_BODY_SIZE];
} gcode_macro_t;

esp_err_t gcode_macros_init(void);
size_t gcode_macros_count(void);
esp_err_t gcode_macros_get(size_t index, gcode_macro_t *macro);
esp_err_t gcode_macros_find(const char *code, gcode_macro_t *macro);
esp_err_t gcode_macros_set(const char *code, const char *body);
esp_err_t gcode_macros_delete(const char *code);
int gcode_macro_code_valid(const char *code);

#endif
