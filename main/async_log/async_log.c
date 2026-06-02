// async_log.c
#include "async_log.h"
#include <string.h>
#include <stdarg.h>
#include <stdio.h>

// 日志消息结构体（放入队列）
typedef struct {
    esp_log_level_t level;                       // 日志级别
    char tag[32];                                // 标签（如 "TCP"）
    char msg[ASYNC_LOG_MSG_MAX_LEN];             // 格式化后的消息内容
} async_log_msg_t;

// 静态资源（模块私有）
static QueueHandle_t s_log_queue = NULL;         // 队列句柄
static TaskHandle_t  s_log_task = NULL;          // 日志任务句柄

// 函数前向声明
static void async_log_task(void *arg);

// ==================== 初始化函数 ====================
void async_log_init(void)
{
    // 步骤1：创建队列
    s_log_queue = xQueueCreate(ASYNC_LOG_QUEUE_LEN, sizeof(async_log_msg_t));
    if (s_log_queue == NULL) {
        // 队列创建失败，降级为同步模式（不创建任务）
        printf("ERROR: async_log_init: Failed to create queue, async logging disabled.\n");
        return;
    }

    // 步骤2：创建日志任务（低优先级）
    BaseType_t ret = xTaskCreate(
        async_log_task,
        "async_log",
        ASYNC_LOG_TASK_STACK,
        NULL,
        ASYNC_LOG_TASK_PRIORITY,
        &s_log_task
    );

    // 步骤3：错误处理
    if (ret != pdPASS) {
        // 任务创建失败，清理队列并降级为同步模式
        vQueueDelete(s_log_queue);
        s_log_queue = NULL;
        printf("ERROR: async_log_init: Failed to create task, async logging disabled.\n");
        return;
    }

    // 初始化成功，发送一条提示日志（验证异步工作）
    esp_log_write(ESP_LOG_INFO, "ASYNC_LOG", "Async logging initialized (queue_len=%d, stack=%d, prio=%d)\n",
                  ASYNC_LOG_QUEUE_LEN, ASYNC_LOG_TASK_STACK, ASYNC_LOG_TASK_PRIORITY);
}

// ==================== 内部写入函数 ====================
void async_log_write(esp_log_level_t level, const char *tag, const char *format, ...)
{
    // 降级处理：如果异步日志未初始化，直接同步输出
    if (s_log_queue == NULL) {
        va_list args;
        va_start(args, format);
        char buf[ASYNC_LOG_MSG_MAX_LEN];
        vsnprintf(buf, sizeof(buf), format, args);
        va_end(args);
        esp_log_write(level, tag, "%s\n", buf);
        return;
    }

    // 组装消息结构体
    async_log_msg_t msg;
    msg.level = level;

    // 安全复制 tag（防止传入的 tag 是临时字符串）
    strncpy(msg.tag, tag, sizeof(msg.tag) - 1);
    msg.tag[sizeof(msg.tag) - 1] = '\0';

    // 格式化消息内容
    va_list args;
    va_start(args, format);
    vsnprintf(msg.msg, sizeof(msg.msg), format, args);
    va_end(args);

    // 非阻塞发送到队列（超时时间为0，队列满时立即返回失败）
    if (xQueueSend(s_log_queue, &msg, 0) != pdTRUE) {
        // 队列满：丢弃该日志，并统计丢弃次数（每100次打印一次警告）
        static uint32_t drop_count = 0;
        drop_count++;
        if (drop_count % 100 == 1) {
            // 临时使用同步输出警告（避免递归调用）
            esp_log_write(ESP_LOG_WARN, "ASYNC_LOG", "Log queue full, dropped %lu messages\n",
                          (unsigned long)drop_count);
        }
    }
}

// ==================== 日志任务 ====================
static void async_log_task(void *arg)
{
    async_log_msg_t msg;

    while (1) {
        // 阻塞等待队列中的日志消息
        if (xQueueReceive(s_log_queue, &msg, portMAX_DELAY) == pdTRUE) {
            // 输出日志（调用 ESP-IDF 底层接口）
            esp_log_write(msg.level, msg.tag, "%s\n", msg.msg);
        }
    }
}