#ifndef UPPER_GCODE_H
#define UPPER_GCODE_H

#include <stddef.h>
#include "esp_err.h"
#include "gcode_parser.h"

#define UPPER_GCODE_MAX_EXPANSION 8
#define UPPER_GCODE_COMMAND_SIZE 128

typedef struct {
    char commands[UPPER_GCODE_MAX_EXPANSION][UPPER_GCODE_COMMAND_SIZE];
    size_t count;
    int macro_expanded;
} upper_gcode_result_t;

/*
 * Validate/tokenize an RS274-style block and resolve a single configured
 * G/M/T macro. Native GRBL blocks are returned unchanged (without comments).
 * Macro bodies are returned as individual lines; execution/ACK sequencing
 * belongs to the GRBL session owner.
 */
esp_err_t upper_gcode_prepare(const char *line, upper_gcode_result_t *result);

#endif
