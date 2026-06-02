// log_redirect.h
#ifndef LOG_REDIRECT_H
#define LOG_REDIRECT_H

#include "async_log.h"

// === 替换 ESP_LOG 系列 ===
#define ESP_LOGI(tag, format, ...) \
    ASYNC_LOGI(tag, format, ##__VA_ARGS__)

#define ESP_LOGW(tag, format, ...) \
    ASYNC_LOGW(tag, format, ##__VA_ARGS__)

#define ESP_LOGE(tag, format, ...) \
    ASYNC_LOGE(tag, format, ##__VA_ARGS__)

#define ESP_LOGD(tag, format, ...) \
    ASYNC_LOGD(tag, format, ##__VA_ARGS__)

#endif