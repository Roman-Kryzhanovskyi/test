#define LOG_COLOR_RED     "\033[0;31m"
#define LOG_COLOR_GREEN   "\033[0;32m"
#define LOG_COLOR_YELLOW "\033[0;33m"
#define LOG_COLOR_RESET   "\033[0m"

#define LOGS(tag, fmt, ...) \
    printf("%s: " fmt " ... ", tag, ##__VA_ARGS__)

#define LOGI(tag, fmt, ...) \
    printf("%s: " fmt "\n", tag, ##__VA_ARGS__)

#define LOGOK() \
    printf(LOG_COLOR_GREEN "OK" LOG_COLOR_RESET "\n")

#define LOGW(message) \
    printf(LOG_COLOR_YELLOW "WARN: %s" LOG_COLOR_RESET "\n", message)

#define LOGE(message, err) \
    printf(LOG_COLOR_RED "ERR: %s (%d: %s)" LOG_COLOR_RESET "\n", \
           message, (int)(err), esp_err_to_name(err))