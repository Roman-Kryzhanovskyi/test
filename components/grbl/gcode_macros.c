#include "gcode_macros.h"

#include <ctype.h>
#include <string.h>
#include <strings.h>
#include <stdbool.h>
#include "nvs.h"
#include "nvs_flash.h"

#define MACRO_NVS_NAMESPACE "gcode"
#define MACRO_NVS_KEY       "macro_table"

static gcode_macro_t s_macros[GCODE_MACRO_COUNT];
static bool s_initialized;

int gcode_macro_code_valid(const char *code)
{
    if (!code || !code[0]) return 0;
    char prefix = (char)toupper((unsigned char)code[0]);
    if (prefix != 'G' && prefix != 'M' && prefix != 'T') return 0;
    size_t len = strlen(code);
    if (len < 2 || len >= GCODE_MACRO_CODE_SIZE || !isdigit((unsigned char)code[1]))
        return 0;
    bool dot_seen = false;
    for (size_t i = 2; i < len; ++i) {
        if (code[i] == '.') {
            if (dot_seen || i == len - 1) return 0;
            dot_seen = true;
        } else if (!isdigit((unsigned char)code[i])) {
            return 0;
        }
    }
    return 1;
}

static esp_err_t save_table(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(MACRO_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, MACRO_NVS_KEY, s_macros, sizeof(s_macros));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t gcode_macros_init(void)
{
    if (s_initialized) return ESP_OK;
    memset(s_macros, 0, sizeof(s_macros));
    nvs_handle_t h;
    esp_err_t err = nvs_open(MACRO_NVS_NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        s_initialized = true;
        return ESP_OK;
    }
    if (err != ESP_OK) return err;
    size_t size = sizeof(s_macros);
    err = nvs_get_blob(h, MACRO_NVS_KEY, s_macros, &size);
    nvs_close(h);
    if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    else if (err == ESP_OK && size != sizeof(s_macros)) err = ESP_ERR_INVALID_SIZE;
    if (err == ESP_OK) s_initialized = true;
    return err;
}

size_t gcode_macros_count(void)
{
    size_t count = 0;
    for (size_t i = 0; i < GCODE_MACRO_COUNT; ++i)
        if (s_macros[i].code[0]) ++count;
    return count;
}

esp_err_t gcode_macros_get(size_t index, gcode_macro_t *macro)
{
    if (!s_initialized || !macro) return ESP_ERR_INVALID_ARG;
    if (index >= GCODE_MACRO_COUNT) return ESP_ERR_INVALID_ARG;
    if (!s_macros[index].code[0]) return ESP_ERR_NOT_FOUND;
    *macro = s_macros[index];
    return ESP_OK;
}

esp_err_t gcode_macros_find(const char *code, gcode_macro_t *macro)
{
    if (!s_initialized || !gcode_macro_code_valid(code) || !macro)
        return ESP_ERR_INVALID_ARG;
    for (size_t i = 0; i < GCODE_MACRO_COUNT; ++i) {
        if (s_macros[i].code[0] && strcasecmp(s_macros[i].code, code) == 0) {
            *macro = s_macros[i];
            return ESP_OK;
        }
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t gcode_macros_set(const char *code, const char *body)
{
    if (!s_initialized || !gcode_macro_code_valid(code) || !body)
        return ESP_ERR_INVALID_ARG;
    size_t len = strlen(body);
    if (len == 0 || len >= GCODE_MACRO_BODY_SIZE) return ESP_ERR_INVALID_SIZE;
    for (size_t i = 0; i < len; ++i)
        if ((unsigned char)body[i] < 0x20 && body[i] != '\n' && body[i] != '\r' && body[i] != '\t')
            return ESP_ERR_INVALID_ARG;

    int slot = -1;
    for (size_t i = 0; i < GCODE_MACRO_COUNT; ++i) {
        if (s_macros[i].code[0] && strcasecmp(s_macros[i].code, code) == 0) {
            slot = (int)i; break;
        }
        if (!s_macros[i].code[0] && slot < 0) slot = (int)i;
    }
    if (slot < 0) return ESP_ERR_NO_MEM;

    gcode_macro_t old = s_macros[slot];
    memset(&s_macros[slot], 0, sizeof(s_macros[slot]));
    for (size_t i = 0; code[i] && i < sizeof(s_macros[slot].code)-1; ++i)
        s_macros[slot].code[i] = (char)toupper((unsigned char)code[i]);
    memcpy(s_macros[slot].body, body, len);
    esp_err_t err = save_table();
    if (err != ESP_OK) s_macros[slot] = old;
    return err;
}

esp_err_t gcode_macros_delete(const char *code)
{
    if (!s_initialized || !gcode_macro_code_valid(code)) return ESP_ERR_INVALID_ARG;
    for (size_t i = 0; i < GCODE_MACRO_COUNT; ++i) {
        if (s_macros[i].code[0] && strcasecmp(s_macros[i].code, code) == 0) {
            gcode_macro_t old = s_macros[i];
            memset(&s_macros[i], 0, sizeof(s_macros[i]));
            esp_err_t err = save_table();
            if (err != ESP_OK) s_macros[i] = old;
            return err;
        }
    }
    return ESP_ERR_NOT_FOUND;
}
