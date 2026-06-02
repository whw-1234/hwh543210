#include "app_state.h"

#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define TAG "APP_STATE"

static app_state_t s_state;
static SemaphoreHandle_t s_lock = NULL;

static void app_state_reset_locked(void)
{
    memset(&s_state, 0, sizeof(s_state));

    s_state.wifi = WIFI_DISCONNECTED;
    s_state.tcp = TCP_DISCONNECTED;
    s_state.mqtt = MQTT_DISCONNECTED;
    s_state.omni = OMNI_NOT_READY;
    s_state.conversation = CONV_IDLE;

    s_state.preinit_done = false;
    s_state.music_playing = false;
    s_state.ota_running = false;
    s_state.error = false;
}

static bool app_state_ensure_lock(void)
{
    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
        if (s_lock == NULL) {
            ESP_LOGE(TAG, "create mutex failed");
            return false;
        }
    }

    return true;
}

static bool app_state_lock(void)
{
    if (!app_state_ensure_lock()) {
        return false;
    }

    if (xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        ESP_LOGE(TAG, "take mutex failed");
        return false;
    }

    return true;
}

static void app_state_unlock(void)
{
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
}

static void log_state_snapshot_locked(const char *reason)
{
    ESP_LOGI(TAG,
             "[%s] wifi=%s tcp=%s mqtt=%s omni=%s conv=%s preinit=%d music=%d ota=%d error=%d",
             reason ? reason : "state",
             app_wifi_state_name(s_state.wifi),
             app_tcp_state_name(s_state.tcp),
             app_mqtt_state_name(s_state.mqtt),
             app_omni_state_name(s_state.omni),
             app_conversation_state_name(s_state.conversation),
             s_state.preinit_done,
             s_state.music_playing,
             s_state.ota_running,
             s_state.error);
}

void app_state_init(void)
{
    if (!app_state_lock()) {
        return;
    }

    app_state_reset_locked();
    log_state_snapshot_locked("init");

    app_state_unlock();
}

const app_state_t *app_state_get(void)
{
    ESP_LOGW("APP_STATE", "app_state_get() is deprecated, use app_state_snapshot() instead");

    /*
     * 兼容旧代码。
     * 新代码不要长期持有这个指针，也不要修改它。
     * 推荐使用 app_state_snapshot()。
     */
    return &s_state;
}

void app_state_snapshot(app_state_t *out)
{
    if (out == NULL) {
        return;
    }

    if (!app_state_lock()) {
        memset(out, 0, sizeof(*out));
        return;
    }

    *out = s_state;

    app_state_unlock();
}

void app_state_dispatch(app_event_t event)
{
    if (!app_state_lock()) {
        return;
    }

    ESP_LOGI(TAG, "EVENT: %s", app_event_name(event));

    switch (event) {
        case APP_EVT_START:
            s_state.error = false;

            if (s_state.wifi == WIFI_DISCONNECTED) {
                s_state.wifi = WIFI_CONNECTING;
            }
            break;

        case APP_EVT_WIFI_CONNECTING:
            s_state.wifi = WIFI_CONNECTING;
            break;

        case APP_EVT_WIFI_CONNECTED:
            s_state.wifi = WIFI_GOT_IP;
            s_state.error = false;
            break;

        case APP_EVT_WIFI_DISCONNECTED:
            /*
             * WiFi 断开是底层网络不可用。
             * 这里可以统一回退 TCP/MQTT/Omni。
             *
             * 注意：
             * TCP 断开不再影响 MQTT；
             * 但 WiFi 断开时 MQTT 确实不可能保持业务可用。
             */
            s_state.wifi = WIFI_DISCONNECTED;
            s_state.tcp = TCP_DISCONNECTED;
            s_state.mqtt = MQTT_DISCONNECTED;
            s_state.omni = OMNI_NOT_READY;

            if (s_state.conversation != CONV_IDLE) {
                s_state.conversation = CONV_IDLE;
            }
            break;

        case APP_EVT_TCP_CONNECTING:
            if (s_state.wifi == WIFI_GOT_IP) {
                s_state.tcp = TCP_CONNECTING;
            }
            break;

        case APP_EVT_TCP_CONNECTED:
            if (s_state.wifi == WIFI_GOT_IP) {
                s_state.tcp = TCP_CONNECTED;
            }
            break;

        case APP_EVT_TCP_DISCONNECTED:
            /*
             * 关键修改：
             * TCP 与 MQTT 已解耦。
             * TCP 断开只影响 TCP 状态，不再强制修改 MQTT 状态。
             */
            s_state.tcp = TCP_DISCONNECTED;
            break;

        case APP_EVT_MQTT_CONNECTING:
            if (s_state.wifi == WIFI_GOT_IP) {
                s_state.mqtt = MQTT_CONNECTING;
            }
            break;

        case APP_EVT_MQTT_CONNECTED:
            if (s_state.wifi == WIFI_GOT_IP) {
                s_state.mqtt = MQTT_CONNECTED;
            }
            break;

        case APP_EVT_MQTT_DISCONNECTED:
            s_state.mqtt = MQTT_DISCONNECTED;
            break;

        case APP_EVT_PREINIT_DONE:
            s_state.preinit_done = true;
            break;

        case APP_EVT_PREINIT_RESET:
            s_state.preinit_done = false;
            s_state.omni = OMNI_NOT_READY;
            break;

        case APP_EVT_OMNI_PRECONNECTING:
            if (s_state.preinit_done && s_state.wifi == WIFI_GOT_IP) {
                s_state.omni = OMNI_PRECONNECTING;
            }
            break;

        case APP_EVT_OMNI_PRECONNECTED:
            s_state.omni = OMNI_PRECONNECTED;

            if (s_state.conversation == CONV_IDLE) {
                s_state.conversation = CONV_WAKEUP_LISTENING;
            }
            break;

        case APP_EVT_OMNI_PRECONNECT_FAILED:
            s_state.omni = OMNI_NOT_READY;
            break;

        case APP_EVT_OMNI_DISCONNECTED:
            s_state.omni = OMNI_NOT_READY;

            if (s_state.conversation != CONV_IDLE) {
                s_state.conversation = CONV_IDLE;
            }
            break;

        case APP_EVT_WAKEUP_LISTEN_REQUEST:
            if (s_state.omni == OMNI_PRECONNECTED &&
                (s_state.conversation == CONV_IDLE ||
                 s_state.conversation == CONV_FOLLOWUP_WAITING)) {
                s_state.conversation = CONV_WAKEUP_LISTENING;
            }
            break;

        case APP_EVT_WAKEUP_DETECTED:
            if (s_state.omni == OMNI_PRECONNECTED &&
                (s_state.conversation == CONV_IDLE ||
                 s_state.conversation == CONV_WAKEUP_LISTENING ||
                 s_state.conversation == CONV_FOLLOWUP_WAITING)) {
                s_state.conversation = CONV_PLAYING_PROMPT;
            }
            break;

        case APP_EVT_PROMPT_FINISHED:
            if (s_state.conversation == CONV_PLAYING_PROMPT) {
                s_state.conversation = CONV_RECORDING;
            }
            break;

        case APP_EVT_REALTIME_SPEECH_START:
            if (s_state.omni == OMNI_PRECONNECTED &&
                (s_state.conversation == CONV_PLAYING_PROMPT ||
                 s_state.conversation == CONV_WAKEUP_LISTENING ||
                 s_state.conversation == CONV_FOLLOWUP_WAITING)) {
                s_state.conversation = CONV_RECORDING;
            }
            break;

        case APP_EVT_REALTIME_SPEECH_STOP:
            if (s_state.conversation == CONV_RECORDING) {
                s_state.conversation = CONV_WAITING_RESPONSE;
            }
            break;

        case APP_EVT_WAITING_RESPONSE:
            if (s_state.conversation == CONV_RECORDING ||
                s_state.conversation == CONV_PLAYING_PROMPT) {
                s_state.conversation = CONV_WAITING_RESPONSE;
            }
            break;

        case APP_EVT_TTS_STARTED:
            if (s_state.omni == OMNI_PRECONNECTED) {
                s_state.conversation = CONV_PLAYING_TTS;
            }
            break;

        case APP_EVT_TTS_FINISHED:
            if (s_state.conversation == CONV_PLAYING_TTS ||
                s_state.conversation == CONV_RECORDING ||
                s_state.conversation == CONV_WAITING_RESPONSE) {
                s_state.conversation = CONV_FOLLOWUP_WAITING;
            }
            break;

        case APP_EVT_CONVERSATION_TIMEOUT:
            s_state.conversation = CONV_IDLE;
            break;

        case APP_EVT_CONVERSATION_RESET:
            s_state.conversation = CONV_IDLE;
            break;

        case APP_EVT_MUSIC_STARTED:
            s_state.music_playing = true;
            break;

        case APP_EVT_MUSIC_STOPPED:
            s_state.music_playing = false;
            break;

        case APP_EVT_OTA_STARTED:
            s_state.ota_running = true;

            /*
             * OTA 期间建议业务对话回到空闲，避免音频/网络资源抢占。
             */
            if (s_state.conversation != CONV_IDLE) {
                s_state.conversation = CONV_IDLE;
            }
            break;

        case APP_EVT_OTA_FINISHED:
            s_state.ota_running = false;
            break;

        case APP_EVT_ERROR:
            s_state.error = true;
            s_state.conversation = CONV_IDLE;
            break;

        case APP_EVT_ERROR_CLEARED:
            s_state.error = false;
            break;

        default:
            ESP_LOGW(TAG, "Unhandled event: %d", (int)event);
            break;
    }

    log_state_snapshot_locked(app_event_name(event));

    app_state_unlock();
}

bool app_state_is_wifi_ready(void)
{
    bool ret = false;

    if (!app_state_lock()) {
        return false;
    }

    ret = (s_state.wifi == WIFI_GOT_IP);

    app_state_unlock();

    return ret;
}

bool app_state_is_tcp_connected(void)
{
    bool ret = false;

    if (!app_state_lock()) {
        return false;
    }

    ret = (s_state.tcp == TCP_CONNECTED);

    app_state_unlock();

    return ret;
}

bool app_state_is_mqtt_connected(void)
{
    bool ret = false;

    if (!app_state_lock()) {
        return false;
    }

    ret = (s_state.mqtt == MQTT_CONNECTED);

    app_state_unlock();

    return ret;
}

bool app_state_is_omni_ready(void)
{
    bool ret = false;

    if (!app_state_lock()) {
        return false;
    }

    ret = (s_state.omni == OMNI_PRECONNECTED);

    app_state_unlock();

    return ret;
}

bool app_state_is_conversation_busy(void)
{
    bool ret = false;

    if (!app_state_lock()) {
        return false;
    }

    ret = (s_state.conversation != CONV_IDLE &&
           s_state.conversation != CONV_WAKEUP_LISTENING &&
           s_state.conversation != CONV_FOLLOWUP_WAITING);

    app_state_unlock();

    return ret;
}

bool app_state_is_preinit_done(void)
{
    bool ret = false;

    if (!app_state_lock()) {
        return false;
    }

    ret = s_state.preinit_done;

    app_state_unlock();

    return ret;
}

bool app_state_is_music_playing(void)
{
    bool ret = false;

    if (!app_state_lock()) {
        return false;
    }

    ret = s_state.music_playing;

    app_state_unlock();

    return ret;
}

bool app_state_is_ota_running(void)
{
    bool ret = false;

    if (!app_state_lock()) {
        return false;
    }

    ret = s_state.ota_running;

    app_state_unlock();

    return ret;
}

bool app_state_has_error(void)
{
    bool ret = false;

    if (!app_state_lock()) {
        return false;
    }

    ret = s_state.error;

    app_state_unlock();

    return ret;
}

const char *app_wifi_state_name(wifi_state_t state)
{
    switch (state) {
        case WIFI_DISCONNECTED: return "WIFI_DISCONNECTED";
        case WIFI_CONNECTING: return "WIFI_CONNECTING";
        case WIFI_GOT_IP: return "WIFI_GOT_IP";
        default: return "WIFI_UNKNOWN";
    }
}

const char *app_tcp_state_name(tcp_conn_state_t state)
{
    switch (state) {
        case TCP_DISCONNECTED: return "TCP_DISCONNECTED";
        case TCP_CONNECTING: return "TCP_CONNECTING";
        case TCP_CONNECTED: return "TCP_CONNECTED";
        default: return "TCP_UNKNOWN";
    }
}

const char *app_mqtt_state_name(mqtt_conn_state_t state)
{
    switch (state) {
        case MQTT_DISCONNECTED: return "MQTT_DISCONNECTED";
        case MQTT_CONNECTING: return "MQTT_CONNECTING";
        case MQTT_CONNECTED: return "MQTT_CONNECTED";
        default: return "MQTT_UNKNOWN";
    }
}

const char *app_omni_state_name(omni_state_t state)
{
    switch (state) {
        case OMNI_NOT_READY: return "OMNI_NOT_READY";
        case OMNI_PRECONNECTING: return "OMNI_PRECONNECTING";
        case OMNI_PRECONNECTED: return "OMNI_PRECONNECTED";
        default: return "OMNI_UNKNOWN";
    }
}

const char *app_conversation_state_name(conversation_state_t state)
{
    switch (state) {
        case CONV_IDLE: return "CONV_IDLE";
        case CONV_WAKEUP_LISTENING: return "CONV_WAKEUP_LISTENING";
        case CONV_PLAYING_PROMPT: return "CONV_PLAYING_PROMPT";
        case CONV_RECORDING: return "CONV_RECORDING";
        case CONV_WAITING_RESPONSE: return "CONV_WAITING_RESPONSE";
        case CONV_PLAYING_TTS: return "CONV_PLAYING_TTS";
        case CONV_FOLLOWUP_WAITING: return "CONV_FOLLOWUP_WAITING";
        default: return "CONV_UNKNOWN";
    }
}

const char *app_event_name(app_event_t event)
{
    switch (event) {
        case APP_EVT_START: return "APP_EVT_START";

        case APP_EVT_WIFI_CONNECTING: return "APP_EVT_WIFI_CONNECTING";
        case APP_EVT_WIFI_CONNECTED: return "APP_EVT_WIFI_CONNECTED";
        case APP_EVT_WIFI_DISCONNECTED: return "APP_EVT_WIFI_DISCONNECTED";

        case APP_EVT_TCP_CONNECTING: return "APP_EVT_TCP_CONNECTING";
        case APP_EVT_TCP_CONNECTED: return "APP_EVT_TCP_CONNECTED";
        case APP_EVT_TCP_DISCONNECTED: return "APP_EVT_TCP_DISCONNECTED";

        case APP_EVT_MQTT_CONNECTING: return "APP_EVT_MQTT_CONNECTING";
        case APP_EVT_MQTT_CONNECTED: return "APP_EVT_MQTT_CONNECTED";
        case APP_EVT_MQTT_DISCONNECTED: return "APP_EVT_MQTT_DISCONNECTED";

        case APP_EVT_PREINIT_DONE: return "APP_EVT_PREINIT_DONE";
        case APP_EVT_PREINIT_RESET: return "APP_EVT_PREINIT_RESET";

        case APP_EVT_OMNI_PRECONNECTING: return "APP_EVT_OMNI_PRECONNECTING";
        case APP_EVT_OMNI_PRECONNECTED: return "APP_EVT_OMNI_PRECONNECTED";
        case APP_EVT_OMNI_PRECONNECT_FAILED: return "APP_EVT_OMNI_PRECONNECT_FAILED";
        case APP_EVT_OMNI_DISCONNECTED: return "APP_EVT_OMNI_DISCONNECTED";

        case APP_EVT_WAKEUP_LISTEN_REQUEST: return "APP_EVT_WAKEUP_LISTEN_REQUEST";
        case APP_EVT_WAKEUP_DETECTED: return "APP_EVT_WAKEUP_DETECTED";
        case APP_EVT_PROMPT_FINISHED: return "APP_EVT_PROMPT_FINISHED";

        case APP_EVT_REALTIME_SPEECH_START: return "APP_EVT_REALTIME_SPEECH_START";
        case APP_EVT_REALTIME_SPEECH_STOP: return "APP_EVT_REALTIME_SPEECH_STOP";
        case APP_EVT_WAITING_RESPONSE: return "APP_EVT_WAITING_RESPONSE";

        case APP_EVT_TTS_STARTED: return "APP_EVT_TTS_STARTED";
        case APP_EVT_TTS_FINISHED: return "APP_EVT_TTS_FINISHED";

        case APP_EVT_CONVERSATION_TIMEOUT: return "APP_EVT_CONVERSATION_TIMEOUT";
        case APP_EVT_CONVERSATION_RESET: return "APP_EVT_CONVERSATION_RESET";

        case APP_EVT_MUSIC_STARTED: return "APP_EVT_MUSIC_STARTED";
        case APP_EVT_MUSIC_STOPPED: return "APP_EVT_MUSIC_STOPPED";

        case APP_EVT_OTA_STARTED: return "APP_EVT_OTA_STARTED";
        case APP_EVT_OTA_FINISHED: return "APP_EVT_OTA_FINISHED";

        case APP_EVT_ERROR: return "APP_EVT_ERROR";
        case APP_EVT_ERROR_CLEARED: return "APP_EVT_ERROR_CLEARED";

        default: return "APP_EVT_UNKNOWN";
    }
}