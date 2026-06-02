// async_log.h
#ifndef ASYNC_LOG_H
#define ASYNC_LOG_H

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#ifdef __cplusplus
extern "C" {
#endif

// ==================== 可调参数 ====================
#define ASYNC_LOG_QUEUE_LEN     128     // 队列长度（条数）
#define ASYNC_LOG_MSG_MAX_LEN   256     // 单条日志最大长度（字节）
#define ASYNC_LOG_TASK_STACK    4096    // 日志任务栈大小（字节）
#define ASYNC_LOG_TASK_PRIORITY 2       // 日志任务优先级（低优先级，建议 1~2）

// ==================== API 函数 ====================
/**
 * @brief 初始化异步日志系统
 * @note  必须在创建任何其他任务之前调用（或在 app_main 开头调用）
 */
void async_log_init(void);

/**
 * @brief 内部写入函数（通常通过宏调用）
 * @param level     日志级别（ESP_LOG_xxx）
 * @param tag       日志标签（如 "TCP", "MIC"）
 * @param format    格式化字符串
 * @param ...       可变参数
 */
void async_log_write(esp_log_level_t level, const char *tag, const char *format, ...);

// ==================== 用户宏（替代 ESP_LOGI / ESP_LOGW / ESP_LOGE） ====================
#define ASYNC_LOGI(tag, format, ...) \
    async_log_write(ESP_LOG_INFO, tag, format, ##__VA_ARGS__)

#define ASYNC_LOGW(tag, format, ...) \
    async_log_write(ESP_LOG_WARN, tag, format, ##__VA_ARGS__)

#define ASYNC_LOGE(tag, format, ...) \
    async_log_write(ESP_LOG_ERROR, tag, format, ##__VA_ARGS__)

// 可选：调试日志（需要时可通过宏开关）
#if defined(CONFIG_ASYNC_LOG_DEBUG) || !defined(NDEBUG)
#define ASYNC_LOGD(tag, format, ...) \
    async_log_write(ESP_LOG_DEBUG, tag, format, ##__VA_ARGS__)
#else
#define ASYNC_LOGD(tag, format, ...) ((void)0)
#endif

#ifdef __cplusplus
}
#endif

#endif // ASYNC_LOG_H