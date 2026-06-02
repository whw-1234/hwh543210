#ifndef _WIFI_H_
#define _WIFI_H_

#include "header.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * WiFi 内部状态机（4 状态）。
 *
 * 与 app_state 的 wifi_state_t（3 状态）不同：
 *   WIFI_STATE_CONNECTED 仅代表 L2 已连接、尚未拿到 IP，
 *   业务层不需要感知这个中间态。
 */
typedef enum {
    WIFI_STATE_DISCONNECTED = 0,
    WIFI_STATE_CONNECTING,
    WIFI_STATE_CONNECTED,
    WIFI_STATE_GOT_IP
} WIFI_STATE;

/*
 * 初始化 WiFi 驱动并启动 STA 模式。
 * 内部会直接通过 app_state_dispatch() 通知业务层状态变更，
 * 无需外部传入回调。
 */
void wifi_manager_init(void);

/* 连接指定的 AP */
esp_err_t wifi_manager_connect(const char *ssid, const char *password);

/* 主动断开当前连接 */
esp_err_t wifi_manager_disconnect(void);

/* 获取 IP 地址字符串（仅用于调试） */
const char *wifi_manager_get_ip(void);

/* 获取当前内部状态（唯一状态源） */
WIFI_STATE wifi_manager_get_state(void);

/* 状态名，用于日志 */
const char *wifi_state_name(WIFI_STATE state);

#ifdef __cplusplus
}
#endif

#endif
