#ifndef GCODE_PARSER_H
#define GCODE_PARSER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#define GCODE_MAX_WORDS       32
#define GCODE_MAX_LINE        128

typedef struct {
    char letter;
    double value;
} gcode_word_t;

typedef struct {
    gcode_word_t words[GCODE_MAX_WORDS];
    size_t count;
    bool has_line_number;
    uint32_t line_number;
    bool has_checksum;
    uint8_t checksum;
    bool has_program_delimiter;
} gcode_block_t;

/*
 * Parses one RS274-style block. Supports compact words (G1X10Y5),
 * whitespace, parenthesized comments, semicolon comments, N line
 * numbers, and optional *checksum. It does not execute commands.
 */
esp_err_t gcode_parse_block(const char *line, gcode_block_t *block);

/* Returns the first word with the requested address, or NULL. */
const gcode_word_t *gcode_find_word(const gcode_block_t *block, char letter);

/* XOR checksum of the source bytes preceding '*'. */
uint8_t gcode_calculate_checksum(const char *line, size_t length);

#endif
