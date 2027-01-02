#include "gcode_parser.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

uint8_t gcode_calculate_checksum(const char *line, size_t length)
{
    uint8_t checksum = 0;
    if (!line) return 0;
    for (size_t i = 0; i < length; ++i) checksum ^= (uint8_t)line[i];
    return checksum;
}

const gcode_word_t *gcode_find_word(const gcode_block_t *block, char letter)
{
    if (!block) return NULL;
    letter = (char)toupper((unsigned char)letter);
    for (size_t i = 0; i < block->count; ++i) {
        if (block->words[i].letter == letter) return &block->words[i];
    }
    return NULL;
}

static bool is_word_letter(char c)
{
    c = (char)toupper((unsigned char)c);
    return c >= 'A' && c <= 'Z';
}

esp_err_t gcode_parse_block(const char *line, gcode_block_t *block)
{
    if (!line || !block) return ESP_ERR_INVALID_ARG;

    memset(block, 0, sizeof(*block));

    const char *p = line;
    bool in_comment = false;
    const char *checksum_start = NULL;

    while (*p) {
        unsigned char ch = (unsigned char)*p;

        if (in_comment) {
            if (ch == ')') in_comment = false;
            ++p;
            continue;
        }

        if (ch == '(') {
            in_comment = true;
            ++p;
            continue;
        }
        if (ch == ';') break;
        if (ch == '%') {
            block->has_program_delimiter = true;
            ++p;
            continue;
        }
        if (ch == '*') {
            checksum_start = p;
            ++p;
            while (isspace((unsigned char)*p)) ++p;
            if (!isdigit((unsigned char)*p)) return ESP_ERR_INVALID_ARG;
            char *end = NULL;
            unsigned long value = strtoul(p, &end, 10);
            if (end == p || value > 255) return ESP_ERR_INVALID_ARG;
            block->checksum = (uint8_t)value;
            block->has_checksum = true;
            p = end;
            while (isspace((unsigned char)*p)) ++p;
            if (*p) return ESP_ERR_INVALID_ARG;
            break;
        }

        if (isspace(ch)) {
            ++p;
            continue;
        }

        if (!is_word_letter((char)ch)) return ESP_ERR_INVALID_ARG;
        char letter = (char)toupper(ch);
        ++p;

        while (isspace((unsigned char)*p)) ++p;
        if (!*p || *p == ';' || *p == '(' || *p == '*') {
            return ESP_ERR_INVALID_ARG;
        }

        errno = 0;
        char *end = NULL;
        double value = strtod(p, &end);
        if (end == p || errno == ERANGE || !isfinite(value)) {
            return ESP_ERR_INVALID_ARG;
        }

        if (block->count >= GCODE_MAX_WORDS) return ESP_ERR_NO_MEM;

        if (letter == 'N') {
            if (block->has_line_number || value < 0.0 ||
                value > 4294967295.0 || floor(value) != value) {
                return ESP_ERR_INVALID_ARG;
            }
            block->has_line_number = true;
            block->line_number = (uint32_t)value;
        }

        block->words[block->count].letter = letter;
        block->words[block->count].value = value;
        ++block->count;
        p = end;
    }

    if (in_comment) return ESP_ERR_INVALID_ARG;

    if (block->has_checksum) {
        size_t length = (size_t)(checksum_start - line);
        if (gcode_calculate_checksum(line, length) != block->checksum) {
            return ESP_ERR_INVALID_CRC;
        }
    }

    return ESP_OK;
}
