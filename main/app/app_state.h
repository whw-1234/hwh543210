#ifndef APP_STATE_H
#define APP_STATE_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    WIFI_DISCONNECTED = 0,
    WIFI_CONNECTING,
    WIFI_GOT_IP
} wifi_state_t;

typedef enum {
    TCP_DISCONNECTED = 0,
    TCP_CONNECTING,
    TCP_CONNECTED
} tcp_conn_state_t;

typedef enum {
    MQTT_DISCONNECTED = 0,
    MQTT_CONNECTING,
    MQTT_CONNECTED
} mqtt_conn_state_t;

typedef enum {
    OMNI_NOT_READY = 0,
    OMNI_PRECONNECTING,
    OMNI_PRECONNECTED
} omni_state_t;

typedef enum {
    CONV_IDLE = 0,
    CONV_WAKEUP_LISTENING,
    CONV_PLAYING_PROMPT,
    CONV_RECORDING,
    CONV_WAITING_RESPONSE,
    CONV_PLAYING_TTS,
    CONV_FOLLOWUP_WAITING
} conversation_state_t;

typedef enum {
    APP_EVT_START = 0,

    APP_EVT_WIFI_CONNECTING,
    APP_EVT_WIFI_CONNECTED,
    APP_EVT_WIFI_DISCONNECTED,

    APP_EVT_TCP_CONNECTING,
    APP_EVT_TCP_CONNECTED,
    APP_EVT_TCP_DISCONNECTED,

    APP_EVT_MQTT_CONNECTING,
    APP_EVT_MQTT_CONNECTED,
    APP_EVT_MQTT_DISCONNECTED,

    APP_EVT_PREINIT_DONE,
    APP_EVT_PREINIT_RESET,

    APP_EVT_OMNI_PRECONNECTING,
    APP_EVT_OMNI_PRECONNECTED,
    APP_EVT_OMNI_PRECONNECT_FAILED,
    APP_EVT_OMNI_DISCONNECTED,

    APP_EVT_WAKEUP_LISTEN_REQUEST,
    APP_EVT_WAKEUP_DETECTED,
    APP_EVT_PROMPT_FINISHED,

    APP_EVT_REALTIME_SPEECH_START,
    APP_EVT_REALTIME_SPEECH_STOP,
    APP_EVT_WAITING_RESPONSE,

    APP_EVT_TTS_STARTED,
    APP_EVT_TTS_FINISHED,

    APP_EVT_CONVERSATION_TIMEOUT,
    APP_EVT_CONVERSATION_RESET,

    APP_EVT_MUSIC_STARTED,
    APP_EVT_MUSIC_STOPPED,

    APP_EVT_OTA_STARTED,
    APP_EVT_OTA_FINISHED,

    APP_EVT_ERROR,
    APP_EVT_ERROR_CLEARED
} app_event_t;

typedef struct {
    wifi_state_t wifi;
    tcp_conn_state_t tcp;
    mqtt_conn_state_t mqtt;
    omni_state_t omni;
    conversation_state_t conversation;

    bool preinit_done;
    bool music_playing;
    bool ota_running;
    bool error;
} app_state_t;

/*
 * 初始化 app_state。
 * 必须在其他模块调用 app_state_dispatch/app_state_snapshot 前调用。
 */
void app_state_init(void);

/*
 * 唯一业务状态变更入口。
 * 其他模块不要直接 set app_state 字段。
 */
void app_state_dispatch(app_event_t event);

/*
 * 获取当前状态快照。
 * 推荐业务模块使用这个接口读取状态。
 */
void app_state_snapshot(app_state_t *out);

/*
 * 只读指针。
 * 兼容旧代码用，后续建议逐步替换为 app_state_snapshot()。
 * 不要通过强转修改返回值。
 */
const app_state_t *app_state_get(void);

/*
 * 常用业务判断接口。
 */
bool app_state_is_wifi_ready(void);
bool app_state_is_tcp_connected(void);
bool app_state_is_mqtt_connected(void);
bool app_state_is_omni_ready(void);
bool app_state_is_conversation_busy(void);
bool app_state_is_preinit_done(void);
bool app_state_is_music_playing(void);
bool app_state_is_ota_running(void);
bool app_state_has_error(void);

/*
 * 状态名 / 事件名，主要用于日志。
 */
const char *app_wifi_state_name(wifi_state_t state);
const char *app_tcp_state_name(tcp_conn_state_t state);
const char *app_mqtt_state_name(mqtt_conn_state_t state);
const char *app_omni_state_name(omni_state_t state);
const char *app_conversation_state_name(conversation_state_t state);
const char *app_event_name(app_event_t event);

#ifdef __cplusplus
}
#endif

#endif