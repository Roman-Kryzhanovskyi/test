
#include "wifi_manager.h"


static const char *TAG = "WIFI_MANAGER";

static esp_netif_t *s_sta_netif;
static esp_netif_t *s_ap_netif;
static bool s_initialized;
static volatile bool s_sta_connected;
static volatile bool s_ap_started;
static bool s_sta_configured;
static bool s_manual_disconnect;
static bool s_reconfiguring;
static bool s_pending_credentials;
static uint8_t s_ap_max_connections = WIFI_MANAGER_AP_MAX_CONNECTIONS;
static bool s_reconnect_task_running;
static uint8_t s_retry_count;
static uint8_t s_max_retries = 5;
static uint32_t s_retry_delay_ms = 1000;

static char s_ap_ssid[33];
static char s_ap_password[65];
static char s_connected_ssid[33];
static char s_sta_ip[16] = "0.0.0.0";

static wifi_manager_event_cb_t s_event_callback;
static void *s_event_context;


/* -------------------------------------------------------------------------- */
/* Події та стан                                                               */
/* -------------------------------------------------------------------------- */

static void notify_event(wifi_manager_event_t event)
{
    if (s_event_callback) {
        s_event_callback(event, s_event_context);
    }
}

static bool wifi_is_ap_mode_active(void)
{
    wifi_mode_t mode = WIFI_MODE_NULL;

    if (esp_wifi_get_mode(&mode) != ESP_OK) {
        return false;
    }

    return mode == WIFI_MODE_AP;
}

bool wifi_manager_is_connected(void)
{
    return s_sta_connected;
}

bool wifi_manager_is_ap_active(void)
{
    return s_ap_started;
}

esp_err_t wifi_manager_get_sta_ip_info(esp_netif_ip_info_t *ip_info)
{
    if (!ip_info || !s_sta_netif) {
        return ESP_ERR_INVALID_STATE;
    }

    memset(ip_info, 0, sizeof(*ip_info));
    return esp_netif_get_ip_info(s_sta_netif, ip_info);
}

esp_err_t wifi_manager_get_ap_ip_info(esp_netif_ip_info_t *ip_info)
{
    if (!ip_info || !s_ap_netif) {
        return ESP_ERR_INVALID_STATE;
    }

    memset(ip_info, 0, sizeof(*ip_info));
    return esp_netif_get_ip_info(s_ap_netif, ip_info);
}

esp_err_t wifi_manager_get_status(wifi_manager_status_t *status)
{
    if (!status || !s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    memset(status, 0, sizeof(*status));

    status->sta_connected = s_sta_connected;
    status->ap_active = s_ap_started;

    strncpy(status->ssid, s_connected_ssid, sizeof(status->ssid) - 1);
    strncpy(status->ip, s_sta_ip, sizeof(status->ip) - 1);

    status->ip_valid =
        s_sta_connected && strcmp(s_sta_ip, "0.0.0.0") != 0;

    if (s_sta_connected) {
        wifi_ap_record_t ap_info;

        if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
            status->rssi = ap_info.rssi;
            status->rssi_valid = true;

            if (status->ssid[0] == '\0' && ap_info.ssid[0] != '\0') {
                strncpy(status->ssid,
                        (const char *)ap_info.ssid,
                        sizeof(status->ssid) - 1);

                status->ssid[sizeof(status->ssid) - 1] = '\0';
            }
        }
    }

    return ESP_OK;
}


/* -------------------------------------------------------------------------- */
/* NVS                                                                         */
/* -------------------------------------------------------------------------- */

static esp_err_t load_credentials(char *ssid,
                                  size_t ssid_size,
                                  char *password,
                                  size_t password_size)
{
    nvs_handle_t handle;
    esp_err_t err;

    if (!ssid || !password || ssid_size == 0 || password_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    ssid[0] = '\0';
    password[0] = '\0';

    err = nvs_open(WIFI_MANAGER_NVS_NAMESPACE, NVS_READONLY, &handle);

    if (err != ESP_OK) {
        return err;
    }

    err = nvs_get_str(handle,
                      WIFI_MANAGER_NVS_SSID_KEY,
                      ssid,
                      &ssid_size);

    if (err == ESP_OK && ssid[0] != '\0') {
        size_t stored_pass_size = password_size;

        esp_err_t pass_err = nvs_get_str(handle,
                                         WIFI_MANAGER_NVS_PASS_KEY,
                                         password,
                                         &stored_pass_size);

        if (pass_err != ESP_OK && pass_err != ESP_ERR_NVS_NOT_FOUND) {
            err = pass_err;
        }
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        ssid[0] = '\0';
    }

    nvs_close(handle);

    return err;
}

static esp_err_t save_credentials(const char *ssid, const char *password)
{
    nvs_handle_t handle;
    esp_err_t err;

    if (!ssid || !password || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    err = nvs_open(WIFI_MANAGER_NVS_NAMESPACE, NVS_READWRITE, &handle);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS open: %s", esp_err_to_name(err));
        return err;
    }

    err = nvs_set_str(handle, WIFI_MANAGER_NVS_SSID_KEY, ssid);

    if (err == ESP_OK) {
        err = nvs_set_str(handle, WIFI_MANAGER_NVS_PASS_KEY, password);
    }

    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }

    nvs_close(handle);

    if (err != ESP_OK) {
        ESP_LOGE(TAG,
                 "Не вдалося зберегти Wi-Fi параметри: %s",
                 esp_err_to_name(err));
    }

    return err;
}

#define WIFI_PENDING_SSID_KEY "wifi_next_ssid"
#define WIFI_PENDING_PASS_KEY "wifi_next_pass"

static esp_err_t save_pending_credentials(const char *ssid, const char *password)
{
    nvs_handle_t handle;
    esp_err_t err;
    if (!ssid || !password || ssid[0] == '\0') return ESP_ERR_INVALID_ARG;
    err = nvs_open(WIFI_MANAGER_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_str(handle, WIFI_PENDING_SSID_KEY, ssid);
    if (err == ESP_OK) err = nvs_set_str(handle, WIFI_PENDING_PASS_KEY, password);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

static esp_err_t load_pending_credentials(char *ssid, size_t ssid_size,
                                          char *password, size_t password_size)
{
    nvs_handle_t handle;
    esp_err_t err;
    if (!ssid || !password || !ssid_size || !password_size) return ESP_ERR_INVALID_ARG;
    ssid[0] = '\0';
    password[0] = '\0';
    err = nvs_open(WIFI_MANAGER_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) return err;
    err = nvs_get_str(handle, WIFI_PENDING_SSID_KEY, ssid, &ssid_size);
    if (err == ESP_OK) {
        err = nvs_get_str(handle, WIFI_PENDING_PASS_KEY, password, &password_size);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            password[0] = '\0';
            err = ESP_OK;
        }
    }
    nvs_close(handle);
    return err;
}

static esp_err_t clear_pending_credentials(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(WIFI_MANAGER_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    esp_err_t ssid_err = nvs_erase_key(handle, WIFI_PENDING_SSID_KEY);
    esp_err_t pass_err = nvs_erase_key(handle, WIFI_PENDING_PASS_KEY);
    if (ssid_err != ESP_OK && ssid_err != ESP_ERR_NVS_NOT_FOUND) err = ssid_err;
    else if (pass_err != ESP_OK && pass_err != ESP_ERR_NVS_NOT_FOUND) err = pass_err;
    else err = ESP_OK;
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

static esp_err_t promote_pending_credentials(void)
{
    nvs_handle_t handle;
    char ssid[WIFI_MANAGER_MAX_SSID_LEN + 1] = {0};
    char password[WIFI_MANAGER_MAX_PASS_LEN + 1] = {0};
    size_t ssid_size = sizeof(ssid);
    size_t password_size = sizeof(password);
    esp_err_t err = nvs_open(WIFI_MANAGER_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_get_str(handle, WIFI_PENDING_SSID_KEY, ssid, &ssid_size);
    if (err == ESP_OK) {
        err = nvs_get_str(handle, WIFI_PENDING_PASS_KEY, password, &password_size);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            password[0] = '\0';
            err = ESP_OK;
        }
    }
    if (err == ESP_OK && ssid[0] != '\0')
        err = nvs_set_str(handle, WIFI_MANAGER_NVS_SSID_KEY, ssid);
    if (err == ESP_OK)
        err = nvs_set_str(handle, WIFI_MANAGER_NVS_PASS_KEY, password);
    if (err == ESP_OK) {
        (void)nvs_erase_key(handle, WIFI_PENDING_SSID_KEY);
        (void)nvs_erase_key(handle, WIFI_PENDING_PASS_KEY);
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}


/* -------------------------------------------------------------------------- */
/* JSON та HTTP допоміжні функції                                              */
/* -------------------------------------------------------------------------- */

static wifi_auth_mode_t parse_auth_mode(const char *auth,
                                        const char *password)
{
    if (auth && auth[0] != '\0') {
        if (strcmp(auth, "OPEN") == 0) {
            return WIFI_AUTH_OPEN;
        }

        if (strcmp(auth, "WEP") == 0) {
            return WIFI_AUTH_WEP;
        }

        if (strcmp(auth, "WPA") == 0) {
            return WIFI_AUTH_WPA_PSK;
        }

        if (strcmp(auth, "WPA2") == 0) {
            return WIFI_AUTH_WPA2_PSK;
        }

        if (strcmp(auth, "WPA3") == 0) {
            return WIFI_AUTH_WPA3_PSK;
        }

        if (strcmp(auth, "WPA2_WPA3") == 0) {
            return WIFI_AUTH_WPA2_WPA3_PSK;
        }
    }

    return (!password || password[0] == '\0')
               ? WIFI_AUTH_OPEN
               : WIFI_AUTH_WPA2_PSK;
}

static void json_escape_copy(char *dst,
                             size_t dst_size,
                             const char *src)
{
    size_t out = 0;

    if (!dst || dst_size == 0) {
        return;
    }

    if (!src) {
        dst[0] = '\0';
        return;
    }

    for (size_t i = 0; src[i] != '\0' && out + 1 < dst_size; ++i) {
        unsigned char c = (unsigned char)src[i];

        if (c == '"' || c == '\\') {
            if (out + 2 >= dst_size) {
                break;
            }

            dst[out++] = '\\';
            dst[out++] = (char)c;
        } else if (c == '\n' || c == '\r' || c == '\t') {
            if (out + 2 >= dst_size) {
                break;
            }

            dst[out++] = '\\';

            dst[out++] = (c == '\n')
                             ? 'n'
                             : ((c == '\r') ? 'r' : 't');
        } else if (c >= 0x20) {
            dst[out++] = (char)c;
        }
    }

    dst[out] = '\0';
}

static bool json_get_string(const char *json,
                            const char *key,
                            char *out,
                            size_t out_size)
{
    char pattern[64];
    const char *p;
    size_t out_len = 0;

    if (!json || !key || !out || out_size == 0) {
        return false;
    }

    if (snprintf(pattern, sizeof(pattern), "\"%s\"", key) >=
        (int)sizeof(pattern)) {
        return false;
    }

    p = strstr(json, pattern);

    if (!p) {
        return false;
    }

    p += strlen(pattern);

    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        ++p;
    }

    if (*p++ != ':') {
        return false;
    }

    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        ++p;
    }

    if (*p++ != '"') {
        return false;
    }

    while (*p && *p != '"') {
        char c = *p++;

        if (c == '\\') {
            if (!*p) {
                break;
            }

            c = *p++;

            switch (c) {
                case 'n': c = '\n'; break;
                case 'r': c = '\r'; break;
                case 't': c = '\t'; break;
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                default: break;
            }
        }

        if (out_len + 1 < out_size) {
            out[out_len++] = c;
        }
    }

    out[out_len] = '\0';

    return true;
}

static bool json_get_bool(const char *json,
                          const char *key,
                          bool default_value)
{
    char pattern[64];
    const char *p;

    if (!json || !key) {
        return default_value;
    }

    if (snprintf(pattern, sizeof(pattern), "\"%s\"", key) >=
        (int)sizeof(pattern)) {
        return default_value;
    }

    p = strstr(json, pattern);

    if (!p) {
        return default_value;
    }

    p += strlen(pattern);

    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        ++p;
    }

    if (*p++ != ':') {
        return default_value;
    }

    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        ++p;
    }

    if (strncmp(p, "true", 4) == 0) {
        return true;
    }

    if (strncmp(p, "false", 5) == 0) {
        return false;
    }

    return default_value;
}

static bool read_request_body(httpd_req_t *req,
                              char *buffer,
                              size_t capacity)
{
    int received = 0;
    int remaining;

    if (!req || !buffer || capacity == 0 ||
        (size_t)req->content_len >= capacity) {
        return false;
    }

    remaining = req->content_len;

    while (remaining > 0) {
        int r = httpd_req_recv(req,
                               buffer + received,
                               remaining);

        if (r <= 0) {
            return false;
        }

        received += r;
        remaining -= r;
    }

    buffer[received] = '\0';

    return true;
}

static void url_decode(char *dst,
                       size_t dst_size,
                       const char *src)
{
    size_t out = 0;

    if (!dst || dst_size == 0 || !src) {
        return;
    }

    while (*src && out + 1 < dst_size) {
        if (*src == '+') {
            dst[out++] = ' ';
            ++src;
        } else if (*src == '%' &&
                   src[1] != '\0' &&
                   src[2] != '\0' &&
                   isxdigit((unsigned char)src[1]) &&
                   isxdigit((unsigned char)src[2])) {

            char hex[3] = {
                src[1],
                src[2],
                '\0'
            };

            dst[out++] = (char)strtol(hex, NULL, 16);
            src += 3;
        } else {
            dst[out++] = *src++;
        }
    }

    dst[out] = '\0';
}


/* -------------------------------------------------------------------------- */
/* Автоматичне перемикання STA -> AP                                           */
/* -------------------------------------------------------------------------- */

static void switch_to_ap_mode(void)
{
    esp_err_t err;

    if (s_manual_disconnect || s_reconfiguring || s_sta_connected) {
        return;
    }

    if (s_pending_credentials) {
        esp_err_t clear_err = clear_pending_credentials();
        if (clear_err == ESP_OK) s_pending_credentials = false;
        else ESP_LOGE(TAG, "Не вдалося видалити невдалі тимчасові Wi-Fi параметри: %s",
                      esp_err_to_name(clear_err));
    }

    ESP_LOGW(TAG,
             "Вичерпано %u спроб підключення STA",
             (unsigned)s_max_retries);

    err = esp_wifi_set_mode(WIFI_MODE_AP);

    if (err != ESP_OK) {
        ESP_LOGE(TAG,
                 "Не вдалося перейти в режим AP: %s",
                 esp_err_to_name(err));
        return;
    }

    s_sta_configured = false;
    s_retry_count = 0;
    s_connected_ssid[0] = '\0';

    strcpy(s_sta_ip, "0.0.0.0");

    ESP_LOGI(TAG,
             "Запущено точку доступу '%s'",
             s_ap_ssid);
}


/* -------------------------------------------------------------------------- */
/* Повторні спроби підключення                                                 */
/* -------------------------------------------------------------------------- */

static void schedule_reconnect(void);

static void reconnect_task(void *argument)
{
    (void)argument;

    vTaskDelay(pdMS_TO_TICKS(s_retry_delay_ms));

    s_reconnect_task_running = false;

    if (s_manual_disconnect || s_reconfiguring || s_sta_connected) {
        vTaskDelete(NULL);
        return;
    }

    if (!s_sta_configured) {
        vTaskDelete(NULL);
        return;
    }

    if (s_retry_count < s_max_retries) {
        ++s_retry_count;

        ESP_LOGW(TAG,
                 "Повторне підключення: спроба %u/%u",
                 (unsigned)s_retry_count,
                 (unsigned)s_max_retries);

        esp_err_t err = esp_wifi_connect();

        if (err != ESP_OK) {
            ESP_LOGW(TAG,
                     "esp_wifi_connect: %s",
                     esp_err_to_name(err));

            schedule_reconnect();
        }
    } else {
        switch_to_ap_mode();
    }

    vTaskDelete(NULL);
}

static void schedule_reconnect(void)
{
    if (s_manual_disconnect || s_reconfiguring || s_sta_connected) {
        return;
    }

    if (!s_sta_configured) {
        return;
    }

    if (s_retry_count >= s_max_retries) {
        switch_to_ap_mode();
        return;
    }

    if (s_reconnect_task_running) {
        return;
    }

    s_reconnect_task_running = true;

    if (xTaskCreate(reconnect_task,
                    "wifi_reconnect",
                    2048,
                    NULL,
                    4,
                    NULL) != pdPASS) {

        s_reconnect_task_running = false;

        ESP_LOGE(TAG,
                 "Не вдалося створити задачу повторного підключення");

        switch_to_ap_mode();
    }
}


/* -------------------------------------------------------------------------- */
/* Обробник Wi-Fi подій                                                        */
/* -------------------------------------------------------------------------- */

static void wifi_event_handler(void *argument,
                               esp_event_base_t event_base,
                               int32_t event_id,
                               void *event_data)
{
    (void)argument;

    if (event_base == WIFI_EVENT &&
        event_id == WIFI_EVENT_AP_START) {
        s_ap_started = true;
        notify_event(WIFI_MANAGER_EVENT_AP_STARTED);
        return;
    }

    if (event_base == WIFI_EVENT &&
        event_id == WIFI_EVENT_AP_STOP) {
        s_ap_started = false;
        notify_event(WIFI_MANAGER_EVENT_AP_STOPPED);
        return;
    }

    /* STA запущено */
    if (event_base == WIFI_EVENT &&
        event_id == WIFI_EVENT_STA_START) {

        if (s_sta_configured &&
            !s_manual_disconnect &&
            !s_reconfiguring) {

            /*
             * Перша спроба враховується в загальному ліміті.
             * Наступні чотири спроби виконуються через reconnect_task().
             */
            s_retry_count = 1;

            ESP_LOGI(TAG,
                     "Початкове підключення до '%s' (спроба 1/%u)",
                     s_connected_ssid,
                     (unsigned)s_max_retries);

            esp_err_t err = esp_wifi_connect();

            if (err != ESP_OK) {
                ESP_LOGW(TAG,
                         "Початковий esp_wifi_connect: %s",
                         esp_err_to_name(err));

                schedule_reconnect();
            }
        }

        return;
    }

    /* STA відключено */
    if (event_base == WIFI_EVENT &&
        event_id == WIFI_EVENT_STA_DISCONNECTED) {

        s_sta_connected = false;
        strcpy(s_sta_ip, "0.0.0.0");

        wifi_event_sta_disconnected_t *disconnected =
            (wifi_event_sta_disconnected_t *)event_data;

        if (disconnected) {
            ESP_LOGW(TAG,
                     "STA відключено (reason=%u)",
                     (unsigned)disconnected->reason);
        } else {
            ESP_LOGW(TAG, "STA відключено");
        }

        notify_event(WIFI_MANAGER_EVENT_STA_DISCONNECTED);

        if (s_sta_configured &&
            !s_manual_disconnect &&
            !s_reconfiguring) {

            schedule_reconnect();
        }

        return;
    }

    /* STA отримав IP */
    if (event_base == IP_EVENT &&
        event_id == IP_EVENT_STA_GOT_IP) {

        ip_event_got_ip_t *event =
            (ip_event_got_ip_t *)event_data;

        if (!event) {
            return;
        }

        s_sta_connected = true;
        s_manual_disconnect = false;
        s_reconfiguring = false;
        s_retry_count = 0;

        snprintf(s_sta_ip,
                 sizeof(s_sta_ip),
                 IPSTR,
                 IP2STR(&event->ip_info.ip));

        wifi_ap_record_t ap_info;

        if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
            strncpy(s_connected_ssid,
                    (const char *)ap_info.ssid,
                    sizeof(s_connected_ssid) - 1);

            s_connected_ssid[sizeof(s_connected_ssid) - 1] = '\0';
        }

        ESP_LOGI(TAG,
                 "STA підключено: SSID='%s', IP=%s",
                 s_connected_ssid,
                 s_sta_ip);

        if (s_pending_credentials) {
            esp_err_t promote_err = promote_pending_credentials();
            if (promote_err == ESP_OK) {
                s_pending_credentials = false;
                ESP_LOGI(TAG, "Нові Wi-Fi параметри підтверджено та збережено");
            } else {
                ESP_LOGE(TAG, "Підключення є, але не вдалося підтвердити нові параметри в NVS: %s",
                         esp_err_to_name(promote_err));
            }
        }

        notify_event(WIFI_MANAGER_EVENT_STA_CONNECTED);
    }
}


/* -------------------------------------------------------------------------- */
/* Налаштування точки доступу                                                  */
/* -------------------------------------------------------------------------- */

static esp_err_t configure_ap(void)
{
    wifi_config_t ap_config;

    memset(&ap_config, 0, sizeof(ap_config));

    memcpy(ap_config.ap.ssid,
           s_ap_ssid,
           strlen(s_ap_ssid));

    ap_config.ap.ssid_len = strlen(s_ap_ssid);

    memcpy(ap_config.ap.password,
           s_ap_password,
           strlen(s_ap_password));

    ap_config.ap.max_connection = s_ap_max_connections;

    ap_config.ap.authmode =
        (strlen(s_ap_password) >= 8)
            ? WIFI_AUTH_WPA_WPA2_PSK
            : WIFI_AUTH_OPEN;

    return esp_wifi_set_config(WIFI_IF_AP, &ap_config);
}


/* -------------------------------------------------------------------------- */
/* Ініціалізація Wi-Fi                                                         */
/* -------------------------------------------------------------------------- */

esp_err_t wifi_manager_init(const wifi_manager_config_t *config,
                            wifi_manager_event_cb_t event_callback,
                            void *event_context)
{
    esp_err_t err;

    char saved_ssid[WIFI_MANAGER_MAX_SSID_LEN + 1] = {0};
    char saved_password[WIFI_MANAGER_MAX_PASS_LEN + 1] = {0};

    bool have_credentials = false;

    wifi_init_config_t wifi_config = WIFI_INIT_CONFIG_DEFAULT();

    const wifi_manager_config_t defaults = {
        .ap_ssid = WIFI_MANAGER_AP_SSID,
        .ap_password = WIFI_MANAGER_AP_PASSWORD,
        .max_sta_retries = WIFI_MANAGER_MAX_STA_RETRIES,
        .retry_delay_ms = WIFI_MANAGER_RETRY_DELAY_MS,
        .keep_ap_after_connect = (WIFI_MANAGER_KEEP_AP_AFTER_CONNECT != 0),
        .ap_max_connections = WIFI_MANAGER_AP_MAX_CONNECTIONS,
    };

    wifi_manager_config_t cfg = config ? *config : defaults;

    if (!cfg.ap_ssid) {
        cfg.ap_ssid = defaults.ap_ssid;
    }

    if (!cfg.ap_password) {
        cfg.ap_password = defaults.ap_password;
    }

    if (s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    if (strlen(cfg.ap_ssid) == 0 ||
        strlen(cfg.ap_ssid) > WIFI_MANAGER_MAX_SSID_LEN ||
        strlen(cfg.ap_password) > WIFI_MANAGER_MAX_PASS_LEN) {

        return ESP_ERR_INVALID_ARG;
    }

    strncpy(s_ap_ssid,
            cfg.ap_ssid,
            sizeof(s_ap_ssid) - 1);

    strncpy(s_ap_password,
            cfg.ap_password,
            sizeof(s_ap_password) - 1);

    s_max_retries =
        cfg.max_sta_retries
            ? cfg.max_sta_retries
            : defaults.max_sta_retries;

    s_retry_delay_ms =
        cfg.retry_delay_ms
            ? cfg.retry_delay_ms
            : defaults.retry_delay_ms;

    s_ap_started = false;
    s_pending_credentials = false;

    s_ap_max_connections =
        cfg.ap_max_connections
            ? cfg.ap_max_connections
            : defaults.ap_max_connections;

    s_event_callback = event_callback;
    s_event_context = event_context;

    s_sta_connected = false;
    s_sta_configured = false;
    s_manual_disconnect = false;
    s_reconfiguring = false;
    s_reconnect_task_running = false;
    s_retry_count = 0;

    strcpy(s_sta_ip, "0.0.0.0");
    s_connected_ssid[0] = '\0';

    /* Ініціалізація Wi-Fi */
    err = esp_wifi_init(&wifi_config);

    if (err != ESP_OK) {
        return err;
    }

    /* Створення мережевих інтерфейсів */
    s_sta_netif = esp_netif_create_default_wifi_sta();

    s_ap_netif = esp_netif_create_default_wifi_ap();

    if (!s_sta_netif || !s_ap_netif) {
        ESP_LOGE(TAG, "Не вдалося створити STA/AP netif");
        return ESP_FAIL;
    }

    /* Configure AP before Wi-Fi starts; runtime uses one mode only. */
    err = esp_wifi_set_mode(WIFI_MODE_AP);
    if (err != ESP_OK) return err;

    /* Налаштування AP */
    err = configure_ap();

    if (err != ESP_OK) {
        return err;
    }

    /* Реєстрація обробників подій */
    err = esp_event_handler_instance_register(
        WIFI_EVENT,
        ESP_EVENT_ANY_ID,
        &wifi_event_handler,
        NULL,
        NULL);

    if (err != ESP_OK) {
        return err;
    }

    err = esp_event_handler_instance_register(
        IP_EVENT,
        IP_EVENT_STA_GOT_IP,
        &wifi_event_handler,
        NULL,
        NULL);

    if (err != ESP_OK) {
        return err;
    }

    /* Try staged credentials first; keep known-good credentials intact
       until the candidate receives an IP address. */
    err = load_pending_credentials(saved_ssid, sizeof(saved_ssid),
                                   saved_password, sizeof(saved_password));
    if (err == ESP_OK && saved_ssid[0] != '\0') {
        have_credentials = true;
        s_pending_credentials = true;
        ESP_LOGI(TAG, "Знайдено тимчасові Wi-Fi параметри; перевіряю нову мережу");
    } else {
        if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND)
            ESP_LOGW(TAG, "Не вдалося прочитати тимчасові Wi-Fi параметри: %s",
                     esp_err_to_name(err));
        err = load_credentials(saved_ssid, sizeof(saved_ssid),
                               saved_password, sizeof(saved_password));
        if (err == ESP_OK && saved_ssid[0] != '\0') have_credentials = true;
        else if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND)
            ESP_LOGW(TAG, "Не вдалося прочитати Wi-Fi параметри NVS: %s",
                     esp_err_to_name(err));
    }

    if (have_credentials) {
        wifi_config_t sta_config;

        memset(&sta_config, 0, sizeof(sta_config));

        memcpy(sta_config.sta.ssid,
               saved_ssid,
               strlen(saved_ssid));

        memcpy(sta_config.sta.password,
               saved_password,
               strlen(saved_password));

        /*
         * Є збережені параметри:
         * запускаємо тільки STA.
         *
         * AP буде ввімкнено після вичерпання
         * п'яти спроб підключення.
         */
        err = esp_wifi_set_mode(WIFI_MODE_STA);

        if (err != ESP_OK) {
            return err;
        }

        err = esp_wifi_set_config(WIFI_IF_STA, &sta_config);

        if (err != ESP_OK) {
            return err;
        }

        strncpy(s_connected_ssid,
                saved_ssid,
                sizeof(s_connected_ssid) - 1);

        s_connected_ssid[sizeof(s_connected_ssid) - 1] = '\0';

        s_sta_configured = true;

        ESP_LOGI(TAG,
                 "Знайдено збережену мережу '%s'; запускаю STA",
                 saved_ssid);
    } else {
        /*
         * Немає збережених параметрів:
         * одразу запускаємо AP.
         */
        err = esp_wifi_set_mode(WIFI_MODE_AP);

        if (err != ESP_OK) {
            return err;
        }

        ESP_LOGI(TAG,
                 "Збережених параметрів немає; запускаю AP '%s'",
                 s_ap_ssid);
    }

    s_initialized = true;

    err = esp_wifi_start();

    if (err != ESP_OK) {
        s_initialized = false;
        return err;
    }

    return ESP_OK;
}


/* -------------------------------------------------------------------------- */
/* HTTP API: сканування мереж                                                  */
/* -------------------------------------------------------------------------- */

static esp_err_t api_wifi_scan_handler(httpd_req_t *req)
{
    wifi_mode_t original_mode = WIFI_MODE_NULL;

    wifi_scan_config_t scan_config = {
        .ssid = NULL,
        .bssid = NULL,
        .channel = 0,
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };

    uint16_t ap_count = 0;

    wifi_ap_record_t *records = NULL;
    char *json = NULL;

    size_t capacity;
    size_t used = 0;

    bool restore_ap_only = false;
    bool previous_manual_disconnect = s_manual_disconnect;

    esp_err_t err;

    err = esp_wifi_get_mode(&original_mode);

    if (err != ESP_OK) {
        goto fail;
    }

    if (original_mode == WIFI_MODE_AP) {
        /*
         * Перехід AP -> APSTA породжує STA_START.
         * Не підключаємося під час сканування.
         */
        s_manual_disconnect = true;

        err = esp_wifi_set_mode(WIFI_MODE_APSTA);

        if (err != ESP_OK) {
            s_manual_disconnect = previous_manual_disconnect;
            goto fail;
        }

        restore_ap_only = true;
    }

    err = esp_wifi_scan_start(&scan_config, true);

    if (err != ESP_OK) {
        goto fail;
    }

    err = esp_wifi_scan_get_ap_num(&ap_count);

    if (err != ESP_OK) {
        goto fail;
    }

    if (ap_count > 0) {
        records = calloc(ap_count, sizeof(*records));

        if (!records) {
            err = ESP_ERR_NO_MEM;
            goto fail;
        }

        err = esp_wifi_scan_get_ap_records(&ap_count, records);

        if (err != ESP_OK) {
            goto fail;
        }
    }

    capacity = 4 + ((size_t)ap_count * 160);

    json = malloc(capacity);

    if (!json) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }

    json[used++] = '[';

    for (uint16_t i = 0; i < ap_count; ++i) {
        char escaped_ssid[96];
        int written;

        json_escape_copy(escaped_ssid,
                         sizeof(escaped_ssid),
                         (const char *)records[i].ssid);

        written = snprintf(
            json + used,
            capacity - used,
            "%s{\"ssid\":\"%s\",\"rssi\":%d,\"auth\":%s}",
            (i == 0) ? "" : ",",
            escaped_ssid,
            records[i].rssi,
            (records[i].authmode == WIFI_AUTH_OPEN) ? "false" : "true");

        if (written < 0 ||
            (size_t)written >= capacity - used) {

            err = ESP_FAIL;
            goto fail;
        }

        used += (size_t)written;
    }

    if (used + 2 > capacity) {
        err = ESP_FAIL;
        goto fail;
    }

    json[used++] = ']';
    json[used] = '\0';

    if (restore_ap_only) {
        err = esp_wifi_set_mode(WIFI_MODE_AP);
        s_manual_disconnect = previous_manual_disconnect;
        restore_ap_only = false;

        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Не вдалося повернути Wi-Fi в режим AP");
        }
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, json);

    free(json);
    free(records);

    return ESP_OK;

fail:
    free(json);
    free(records);

    if (restore_ap_only) {
        esp_wifi_set_mode(WIFI_MODE_AP);
        s_manual_disconnect = previous_manual_disconnect;
    }

    ESP_LOGE(TAG,
             "Сканування Wi-Fi не вдалося: %s",
             esp_err_to_name(err));

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_status(req, "500 Internal Server Error");
    httpd_resp_sendstr(req,
                       "{\"ok\":false,\"error\":\"scan_failed\"}");

    return ESP_OK;
}


/* -------------------------------------------------------------------------- */
/* HTTP API: підключення до мережі                                             */
/* -------------------------------------------------------------------------- */

static esp_err_t api_wifi_connect_handler(httpd_req_t *req)
{
    char body[256];

    char ssid[WIFI_MANAGER_MAX_SSID_LEN + 1] = {0};
    char password[WIFI_MANAGER_MAX_PASS_LEN + 1] = {0};
    char auth_mode[24] = {0};

    char escaped_ssid[96];
    char response[384];

    wifi_config_t sta_config;

    bool keep_ap;
    esp_err_t err;

    if (!read_request_body(req, body, sizeof(body))) {
        httpd_resp_set_type(req, "application/json");
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_sendstr(req,
                           "{\"ok\":false,\"error\":\"invalid_body\"}");
        return ESP_OK;
    }

    if (!json_get_string(body, "ssid", ssid, sizeof(ssid)) ||
        ssid[0] == '\0') {

        httpd_resp_set_type(req, "application/json");
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_sendstr(req,
                           "{\"ok\":false,\"error\":\"missing_ssid\"}");

        return ESP_OK;
    }

    json_get_string(body, "password", password, sizeof(password));
    json_get_string(body, "auth_mode", auth_mode, sizeof(auth_mode));

    keep_ap = json_get_bool(body, "keep_ap", true);

    s_keep_ap_after_connect = keep_ap;

    s_manual_disconnect = true;
    s_reconfiguring = true;

    s_sta_connected = false;
    s_retry_count = 0;

    strcpy(s_sta_ip, "0.0.0.0");

    strncpy(s_connected_ssid,
            ssid,
            sizeof(s_connected_ssid) - 1);

    s_connected_ssid[sizeof(s_connected_ssid) - 1] = '\0';

    /*
     * Під час ручного налаштування AP залишається активною.
     */
    esp_wifi_disconnect();

    err = esp_wifi_set_mode(WIFI_MODE_APSTA);

    if (err != ESP_OK) {
        goto connect_error;
    }

    memset(&sta_config, 0, sizeof(sta_config));

    memcpy(sta_config.sta.ssid, ssid, strlen(ssid));

    memcpy(sta_config.sta.password,
           password,
           strlen(password));

    sta_config.sta.threshold.authmode =
        parse_auth_mode(auth_mode, password);

    err = esp_wifi_set_config(WIFI_IF_STA, &sta_config);

    if (err != ESP_OK) {
        goto connect_error;
    }

    s_sta_configured = true;

    /*
     * Ручне підключення також має максимум п'ять спроб.
     * Поточний виклик esp_wifi_connect() буде першою.
     */
    s_retry_count = 1;

    s_manual_disconnect = false;
    s_reconfiguring = false;

    ESP_LOGI(TAG,
             "Ручне підключення до '%s' (спроба 1/%u)",
             ssid,
             (unsigned)s_max_retries);

    err = esp_wifi_connect();

    if (err != ESP_OK) {
        ESP_LOGW(TAG,
                 "Початковий esp_wifi_connect: %s",
                 esp_err_to_name(err));

        schedule_reconnect();
    }

    /*
     * Чекаємо до 10 секунд.
     * Якщо підключення ще не завершилося,
     * повторні спроби продовжаться у фоновому режимі.
     */
    for (int i = 0; i < 40 && !s_sta_connected; ++i) {
        vTaskDelay(pdMS_TO_TICKS(250));
    }

    if (s_sta_connected) {
        err = save_credentials(ssid, password);

        if (err != ESP_OK) {
            ESP_LOGW(TAG,
                     "Підключення є, але параметри не збережено");
        }
    }

    json_escape_copy(escaped_ssid,
                     sizeof(escaped_ssid),
                     s_connected_ssid);

    snprintf(response,
             sizeof(response),
             "{\"ok\":%s,\"connected\":%s,\"ssid\":\"%s\","
             "\"ip\":\"%s\",\"ap_enabled\":%s}",
             s_sta_connected ? "true" : "false",
             s_sta_connected ? "true" : "false",
             escaped_ssid,
             s_sta_ip,
             wifi_is_ap_mode_active() ? "true" : "false");

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, response);

    return ESP_OK;

connect_error:
    s_manual_disconnect = true;
    s_reconfiguring = false;

    ESP_LOGE(TAG,
             "Не вдалося налаштувати підключення STA: %s",
             esp_err_to_name(err));

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_status(req, "500 Internal Server Error");
    httpd_resp_sendstr(req,
                       "{\"ok\":false,\"error\":\"connect_failed\"}");

    return ESP_OK;
}


/* -------------------------------------------------------------------------- */
/* HTTP API: відключення від мережі                                            */
/* -------------------------------------------------------------------------- */

static esp_err_t api_wifi_disconnect_handler(httpd_req_t *req)
{
    char body[128] = {0};

    bool keep_ap = true;

    char response[160];

    if (req->content_len > 0 &&
        (size_t)req->content_len < sizeof(body)) {

        if (read_request_body(req, body, sizeof(body))) {
            keep_ap = json_get_bool(body, "keep_ap", true);
        }
    }

    s_manual_disconnect = true;
    s_reconfiguring = true;

    s_sta_connected = false;
    s_sta_configured = false;

    s_connected_ssid[0] = '\0';

    strcpy(s_sta_ip, "0.0.0.0");

    s_retry_count = 0;

    esp_wifi_disconnect();

    if (!keep_ap) {
        esp_wifi_set_mode(WIFI_MODE_AP);
    } else if (!wifi_is_ap_mode_active()) {
        esp_wifi_set_mode(WIFI_MODE_APSTA);
    }

    s_reconfiguring = false;

    snprintf(response,
             sizeof(response),
             "{\"ok\":true,\"connected\":false,\"ap_enabled\":%s}",
             wifi_is_ap_mode_active() ? "true" : "false");

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, response);

    return ESP_OK;
}


/* -------------------------------------------------------------------------- */
/* HTTP API: статус                                                            */
/* -------------------------------------------------------------------------- */

static esp_err_t api_wifi_status_handler(httpd_req_t *req)
{
    wifi_manager_status_t status;

    char escaped_ssid[96];
    char escaped_ap_ssid[96];
    char response[384];

    if (wifi_manager_get_status(&status) != ESP_OK) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"ok\":false}");
        return ESP_OK;
    }

    json_escape_copy(escaped_ssid,
                     sizeof(escaped_ssid),
                     status.ssid);
    json_escape_copy(escaped_ap_ssid,
                     sizeof(escaped_ap_ssid),
                     s_ap_ssid);

    if (status.rssi_valid) {
        snprintf(response,
                 sizeof(response),
                 "{\"connected\":%s,\"ssid\":\"%s\","
                 "\"ip\":\"%s\",\"rssi\":%d,\"ap_enabled\":%s,"
                 "\"ap_ssid\":\"%s\"}",
                 status.sta_connected ? "true" : "false",
                 escaped_ssid,
                 status.ip,
                 status.rssi,
                 status.ap_active ? "true" : "false",
                 escaped_ap_ssid);
    } else {
        snprintf(response,
                 sizeof(response),
                 "{\"connected\":%s,\"ssid\":\"%s\","
                 "\"ip\":\"%s\",\"rssi\":null,\"ap_enabled\":%s,"
                 "\"ap_ssid\":\"%s\"}",
                 status.sta_connected ? "true" : "false",
                 escaped_ssid,
                 status.ip,
                 status.ap_active ? "true" : "false",
                 escaped_ap_ssid);
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, response);

    return ESP_OK;
}


/* -------------------------------------------------------------------------- */
/* HTTP API: збереження параметрів через /save                                 */
/* -------------------------------------------------------------------------- */

static esp_err_t save_post_handler(httpd_req_t *req)
{
    char body[512];

    char ssid_encoded[128] = {0};
    char password_encoded[128] = {0};

    char ssid[WIFI_MANAGER_MAX_SSID_LEN + 1] = {0};
    char password[WIFI_MANAGER_MAX_PASS_LEN + 1] = {0};

    char *ssid_param;
    char *password_param;

    if (!read_request_body(req, body, sizeof(body))) {
        httpd_resp_send_err(req,
                            HTTPD_400_BAD_REQUEST,
                            "Invalid payload");

        return ESP_FAIL;
    }

    ssid_param = strstr(body, "ssid=");
    password_param = strstr(body, "&pass=");

    if (!ssid_param || !password_param) {
        httpd_resp_send_err(req,
                            HTTPD_400_BAD_REQUEST,
                            "Missing ssid or pass");

        return ESP_FAIL;
    }

    *password_param = '\0';

    strncpy(ssid_encoded,
            ssid_param + 5,
            sizeof(ssid_encoded) - 1);

    strncpy(password_encoded,
            password_param + 6,
            sizeof(password_encoded) - 1);

    url_decode(ssid,
               sizeof(ssid),
               ssid_encoded);

    url_decode(password,
               sizeof(password),
               password_encoded);

    if (ssid[0] == '\0') {
        httpd_resp_send_err(req,
                            HTTPD_400_BAD_REQUEST,
                            "SSID is empty");

        return ESP_FAIL;
    }

    esp_err_t err = save_credentials(ssid, password);

    if (err != ESP_OK) {
        httpd_resp_send_err(req,
                            HTTPD_500_INTERNAL_SERVER_ERROR,
                            "Failed to save credentials");

        return ESP_FAIL;
    }

    ESP_LOGI(TAG,
             "Збережено параметри мережі '%s' через /save",
             ssid);

    httpd_resp_set_type(req, "text/html; charset=utf-8");

    httpd_resp_sendstr(
        req,
        "<h3>Налаштування збережено! Перезавантаження...</h3>");

    vTaskDelay(pdMS_TO_TICKS(1500));

    esp_restart();

    return ESP_OK;
}


/* -------------------------------------------------------------------------- */
/* Реєстрація HTTP обробників                                                  */
/* -------------------------------------------------------------------------- */

esp_err_t wifi_manager_register_http_handlers(httpd_handle_t server)
{
    if (!server || !s_initialized) {
        return ESP_ERR_INVALID_ARG;
    }

    const httpd_uri_t handlers[] = {
        {
            .uri = "/api/wifi/scan",
            .method = HTTP_GET,
            .handler = api_wifi_scan_handler
        },
        {
            .uri = "/api/wifi/connect",
            .method = HTTP_POST,
            .handler = api_wifi_connect_handler
        },
        {
            .uri = "/api/wifi/disconnect",
            .method = HTTP_POST,
            .handler = api_wifi_disconnect_handler
        },
        {
            .uri = "/api/wifi/status",
            .method = HTTP_GET,
            .handler = api_wifi_status_handler
        },
        {
            .uri = "/save",
            .method = HTTP_POST,
            .handler = save_post_handler
        },
    };

    for (size_t i = 0;
         i < sizeof(handlers) / sizeof(handlers[0]);
         ++i) {

        esp_err_t err =
            httpd_register_uri_handler(server, &handlers[i]);

        if (err != ESP_OK) {
            ESP_LOGE(TAG,
                     "Не вдалося зареєструвати HTTP URI '%s': %s",
                     handlers[i].uri,
                     esp_err_to_name(err));

            return err;
        }
    }

    return ESP_OK;
}
