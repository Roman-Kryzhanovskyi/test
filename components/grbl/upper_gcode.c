#include "upper_gcode.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gcode_macros.h"

static void format_macro_code(char prefix, double value, char *out, size_t size)
{
    char number[24];
    snprintf(number, sizeof(number), "%.3f", value);
    size_t n = strlen(number);
    while (n && number[n - 1] == '0') number[--n] = '\0';
    if (n && number[n - 1] == '.') number[--n] = '\0';
    snprintf(out, size, "%c%s", prefix, number);
}

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n-1] == '\r' || s[n-1] == '\n' || s[n-1] == ' ' || s[n-1] == '\t'))
        s[--n] = 0;
}

esp_err_t upper_gcode_prepare(const char *line, upper_gcode_result_t *result)
{
    if (!line || !result) return ESP_ERR_INVALID_ARG;
    memset(result, 0, sizeof(*result));
    if (strlen(line) >= GCODE_MAX_LINE) return ESP_ERR_INVALID_SIZE;

    gcode_block_t block;
    esp_err_t err = gcode_parse_block(line, &block);
    if (err != ESP_OK) return err;
    if (block.has_program_delimiter || block.count == 0) return ESP_OK;

    char macro_code[GCODE_MACRO_CODE_SIZE] = {0};
    const gcode_word_t *m = gcode_find_word(&block, 'M');
    const gcode_word_t *t = gcode_find_word(&block, 'T');
    const gcode_word_t *g = gcode_find_word(&block, 'G');
    gcode_macro_t macro;
    bool found = false;

    /* M6 Tn first looks for a tool-specific Tn macro, then a general M6. */
    if (m && m->value == 6.0 && t && t->value >= 0.0 &&
        t->value <= 999.0 && floor(t->value) == t->value) {
        snprintf(macro_code, sizeof(macro_code), "T%.0f", t->value);
        found = gcode_macros_find(macro_code, &macro) == ESP_OK;
        if (!found) strlcpy(macro_code, "M6", sizeof(macro_code));
    } else if (m && m->value == 6.0) {
        strlcpy(macro_code, "M6", sizeof(macro_code));
    } else if (m) {
        if (m->value >= 0.0) format_macro_code('M', m->value, macro_code, sizeof(macro_code));
    } else if (t && t->value >= 0.0 && t->value <= 999.0 &&
               floor(t->value) == t->value) {
        snprintf(macro_code, sizeof(macro_code), "T%.0f", t->value);
    } else if (g && (g->value == 28.1 || g->value == 30.1)) {
        format_macro_code('G', g->value, macro_code, sizeof(macro_code));
    }

    if (macro_code[0] && !found)
        found = gcode_macros_find(macro_code, &macro) == ESP_OK;

    if (found) {
        char *saveptr = NULL;
        char *part = strtok_r(macro.body, "\r\n", &saveptr);
        while (part) {
            while (*part == ' ' || *part == '\t') ++part;
            trim(part);
            if (*part && *part != ';' && result->count < UPPER_GCODE_MAX_EXPANSION) {
                strlcpy(result->commands[result->count++], part, UPPER_GCODE_COMMAND_SIZE);
            } else if (*part && *part != ';') {
                return ESP_ERR_NO_MEM;
            }
            part = strtok_r(NULL, "\r\n", &saveptr);
        }
        result->macro_expanded = 1;
        return ESP_OK;
    }

    /* Keep source semantics intact for the GRBL-native command subset. */
    char clean[GCODE_MAX_LINE];
    size_t out = 0;
    bool comment = false;
    for (size_t i = 0; line[i] && out < sizeof(clean)-1; ++i) {
        char c = line[i];
        if (comment) { if (c == ')') comment = false; continue; }
        if (c == '(') { comment = true; continue; }
        if (c == ';') break;
        clean[out++] = c;
    }
    clean[out] = 0;
    trim(clean);
    if (clean[0]) {
        strlcpy(result->commands[0], clean, sizeof(result->commands[0]));
        result->count = 1;
    }
    return ESP_OK;
}
