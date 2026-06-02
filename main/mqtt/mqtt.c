#include "mqtt.h"
#include "app_state.h"
#include "crypto_utils.h"

#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include <stdlib.h>

#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "mbedtls/md.h"

static const char *TAG = "MQTT_CORE";

/*
 * 所有 MQTT 模块内部状态收拢到一个结构体。
 */
typedef struct {
    MQTT_STATE state;                       /* 唯一的状态源 */
    esp_mqtt_client_handle_t client;
    mqtt_message_callback_t msg_cb;
    char topic_control[MQTT_TOPIC_MAX_LEN];
    char topic_status[MQTT_TOPIC_MAX_LEN];
    char topic_post_reply[MQTT_TOPIC_MAX_LEN];
    char topic_property_set[MQTT_TOPIC_MAX_LEN];
} mqtt_context_t;

static mqtt_context_t s_mqtt = {
    .state = MQTT_STATE_IDLE,
    .client = NULL,
    .msg_cb = NULL,
    .topic_control = {0},
    .topic_status = {0},
    .topic_post_reply = {0},
    .topic_property_set = {0},
};

const char *mqtt_state_name(MQTT_STATE state)
{
    switch (state) {
        case MQTT_STATE_IDLE:       return "IDLE";
        case MQTT_STATE_CONNECTING: return "CONNECTING";
        case MQTT_STATE_CONNECTED:  return "CONNECTED";
        case MQTT_STATE_ERROR:      return "ERROR";
        default:                    return "UNKNOWN";
    }
}

/*
 * 状态机核心：更新内部状态并通知业务层。
 */
static void mqtt_update_state(MQTT_STATE new_state)
{
    if (s_mqtt.state == new_state) {
        return;
    }

    s_mqtt.state = new_state;

    ESP_LOGI(TAG, "state -> %s", mqtt_state_name(new_state));

    switch (new_state) {
        case MQTT_STATE_CONNECTED:
            app_state_dispatch(APP_EVT_MQTT_CONNECTED);
            break;

        case MQTT_STATE_IDLE:
            app_state_dispatch(APP_EVT_MQTT_DISCONNECTED);
            break;

        case MQTT_STATE_CONNECTING:
            app_state_dispatch(APP_EVT_MQTT_CONNECTING);
            break;

        case MQTT_STATE_ERROR:
        default:
            break;
    }
}

/* =========================================================
 * OneNET 设备 Token 生成
 *
 * 原来由 onenet_token.c 提供，内含自实现的 Base64/HMAC。
 * 现在统一使用 crypto_utils 中的 app_base64_* / app_hmac_*。
 * ========================================================= */

#define ONENET_TOKEN_VERSION    "2018-10-31"
#define ONENET_TOKEN_EXPIRE     1793547352
#define ONENET_SIGN_METHOD      "sha256"
#define ONENET_SIGN_LEN         32

/*
 * 将签名结果中的特殊字符做 URL 编码，拼接到 token 尾部。
 *
 * dst      — 目标缓冲区
 * dst_size — 缓冲区总大小
 * src      — 待编码数据
 * len      — 数据长度
 *
 * 返回 0 成功，-1 空间不足。
 */
static int token_append_url_encoded(char *dst, size_t dst_size,
                                    const uint8_t *src, size_t len)
{
    size_t pos = strlen(dst);

    for (size_t i = 0; i < len; i++) {
        /* 每个字节最多编码为 3 个字符（%XX），加 NUL 至少需要 4 字节余量 */
        const char *enc = NULL;
        char buf[4];

        switch (src[i]) {
        case '+':  enc = "%2B"; break;
        case ' ':  enc = "%20"; break;
        case '/':  enc = "%2F"; break;
        case '?':  enc = "%3F"; break;
        case '%':  enc = "%25"; break;
        case '#':  enc = "%23"; break;
        case '&':  enc = "%26"; break;
        case '=':  enc = "%3D"; break;
        default:
            if (pos + 1 >= dst_size) {
                dst[pos] = '\0';
                return -1;
            }
            dst[pos++] = (char)src[i];
            continue;
        }

        if (pos + 3 >= dst_size) {
            dst[pos] = '\0';
            return -1;
        }
        dst[pos++] = enc[0];
        dst[pos++] = enc[1];
        dst[pos++] = enc[2];
    }

    dst[pos] = '\0';
    return 0;
}

/*
 * 生成 OneNET 设备鉴权 Token。
 *
 * 流程：
 *   1. 拼接 token 前缀（version, resource, expire, method）
 *   2. 将 access_key 从 Base64 解码为二进制密钥
 *   3. 用 HMAC-SHA256 对签名字符串计算签名
 *   4. 将签名结果 Base64 编码后 URL-encode 拼接到 token
 */
static int32_t dev_token_generate(char *token,
                                  size_t token_size,
                                  const char *product_id,
                                  const char *dev_name,
                                  const char *access_key)
{
    uint8_t key_bin[64] = {0};
    uint8_t sign_buf[32] = {0};
    uint8_t b64_buf[64] = {0};
    char sig_str[128] = {0};
    size_t key_len = sizeof(key_bin);
    size_t b64_len = sizeof(b64_buf);

    if (!token || !product_id || !access_key) {
        return -1;
    }

    /* 1. 拼接 token 前缀，每次检查截断 */
    int ret = snprintf(token, token_size, "version=%s", ONENET_TOKEN_VERSION);
    if (ret < 0 || (size_t)ret >= token_size) return -1;

    if (dev_name) {
        ret = snprintf(token + ret, token_size - ret,
                       "&res=products%%2F%s%%2Fdevices%%2F%s",
                       product_id, dev_name);
    } else {
        ret = snprintf(token + strlen(token), token_size - strlen(token),
                       "&res=products%%2F%s", product_id);
    }
    if (ret < 0 || (size_t)ret >= token_size - strlen(token)) return -1;

    size_t used = strlen(token);
    ret = snprintf(token + used, token_size - used,
                   "&et=%lu", (unsigned long)ONENET_TOKEN_EXPIRE);
    if (ret < 0 || (size_t)ret >= token_size - used) return -1;

    used = strlen(token);
    ret = snprintf(token + used, token_size - used,
                   "&method=%s", ONENET_SIGN_METHOD);
    if (ret < 0 || (size_t)ret >= token_size - used) return -1;

    /* 2. Base64 解码 access_key → 二进制密钥 */
    if (app_base64_decode(access_key, strlen(access_key),
                          key_bin, &key_len) != 0) {
        ESP_LOGE(TAG, "access_key base64 decode failed");
        return -1;
    }

    /* 3. 构造签名字符串并计算 HMAC-SHA256 */
    if (dev_name) {
        snprintf(sig_str, sizeof(sig_str),
                 "%lu\n%s\nproducts/%s/devices/%s\n%s",
                 (unsigned long)ONENET_TOKEN_EXPIRE,
                 ONENET_SIGN_METHOD,
                 product_id, dev_name,
                 ONENET_TOKEN_VERSION);
    } else {
        snprintf(sig_str, sizeof(sig_str),
                 "%lu\n%s\nproducts/%s\n%s",
                 (unsigned long)ONENET_TOKEN_EXPIRE,
                 ONENET_SIGN_METHOD,
                 product_id,
                 ONENET_TOKEN_VERSION);
    }

    if (app_hmac_sha256(key_bin, key_len,
                        (const uint8_t *)sig_str, strlen(sig_str),
                        sign_buf, sizeof(sign_buf)) != 0) {
        ESP_LOGE(TAG, "HMAC-SHA256 failed");
        return -1;
    }

    /* 4. 签名结果 → Base64 → URL-encode 拼接 */
    if (app_base64_encode(sign_buf, ONENET_SIGN_LEN,
                          (char *)b64_buf, &b64_len) != 0) {
        ESP_LOGE(TAG, "sign base64 encode failed");
        return -1;
    }

    used = strlen(token);
    ret = snprintf(token + used, token_size - used, "&sign=");
    if (ret < 0 || (size_t)ret >= token_size - used) return -1;

    if (token_append_url_encoded(token, token_size, b64_buf, b64_len) != 0) {
        ESP_LOGE(TAG, "token URL-encode overflow");
        return -1;
    }

    return 0;
}

/* =========================================================
 * MQTT 连接与 AI 中控转发部分
 * ========================================================= */

static void mqtt_make_control_topic(char *buf, size_t buf_len, const char *device_name)
{
    if (!buf || buf_len == 0 || !device_name) {
        return;
    }

    snprintf(buf, buf_len, AI_MQTT_CONTROL_TOPIC_FMT,
             ONENET_PRODUCT_ID, device_name);
}

static void mqtt_make_status_topic(char *buf, size_t buf_len, const char *device_name)
{
    if (!buf || buf_len == 0 || !device_name) {
        return;
    }

    snprintf(buf, buf_len, AI_MQTT_STATUS_TOPIC_FMT,
             ONENET_PRODUCT_ID, device_name);
}

static void mqtt_make_onenet_property_post_reply_topic(char *buf, size_t buf_len)
{
    if (!buf || buf_len == 0) {
        return;
    }

    snprintf(buf, buf_len, "$sys/%s/%s/thing/property/post/reply",
             ONENET_PRODUCT_ID, ONENET_DEVICE_NAME);
}

static void mqtt_make_onenet_property_set_topic(char *buf, size_t buf_len)
{
    if (!buf || buf_len == 0) {
        return;
    }

    snprintf(buf, buf_len, "$sys/%s/%s/thing/property/set",
             ONENET_PRODUCT_ID, ONENET_DEVICE_NAME);
}

static void mqtt_make_onenet_property_post_topic(char *buf, size_t buf_len)
{
    if (!buf || buf_len == 0) {
        return;
    }

    snprintf(buf, buf_len, "$sys/%s/%s/thing/property/post",
             ONENET_PRODUCT_ID, ONENET_DEVICE_NAME);
}

const char *mqtt_get_self_control_topic(void)
{
    return s_mqtt.topic_control;
}

const char *mqtt_get_self_status_topic(void)
{
    return s_mqtt.topic_status;
}

const char *mqtt_get_onenet_property_post_reply_topic(void)
{
    return s_mqtt.topic_post_reply;
}

const char *mqtt_get_onenet_property_set_topic(void)
{
    return s_mqtt.topic_property_set;
}

static esp_err_t mqtt_publish_raw(const char *topic,
                                  const char *payload,
                                  int qos,
                                  int retain)
{
    int msg_id;

    if (!topic || !payload) {
        ESP_LOGE(TAG, "发布原始消息参数无效");
        return ESP_ERR_INVALID_ARG;
    }

    if (!s_mqtt.client || s_mqtt.state != MQTT_STATE_CONNECTED) {
        ESP_LOGW(TAG, "MQTT未连接, topic=%s", topic);
        return ESP_ERR_INVALID_STATE;
    }

    msg_id = esp_mqtt_client_publish(s_mqtt.client,
                                     topic, payload, 0, qos, retain);
    if (msg_id < 0) {
        ESP_LOGE(TAG, "发布原始消息失败, topic=%s", topic);
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "发布原始消息成功, topic=%s, msg_id=%d, payload=%s",
             topic, msg_id, payload);

    return ESP_OK;
}

esp_err_t onenet_subscribe_property_post_reply_topic(int qos)
{
    if (strlen(s_mqtt.topic_post_reply) == 0) {
        ESP_LOGE(TAG, "属性发布回复主题为空");
        return ESP_ERR_INVALID_STATE;
    }

    if (!mqtt_client_subscribe_topic(s_mqtt.topic_post_reply, qos)) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

esp_err_t onenet_subscribe_property_set_topic(int qos)
{
    if (strlen(s_mqtt.topic_property_set) == 0) {
        ESP_LOGE(TAG, "属性设置主题为空");
        return ESP_ERR_INVALID_STATE;
    }

    if (!mqtt_client_subscribe_topic(s_mqtt.topic_property_set, qos)) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

/*
 * MQTT 事件回调。
 *
 * 状态变更只通过 app_state_dispatch() 通知业务层，
 * 不再通过 system_event_group 中转持久状态。
 * 瞬时事件（消息到达）仍走 event_group。
 */
static void mqtt_event_handler(void *handler_args,
                               esp_event_base_t base,
                               int32_t event_id,
                               void *event_data)
{
    esp_mqtt_event_handle_t event = (esp_mqtt_event_handle_t)event_data;

    (void)handler_args;
    (void)base;

    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "OneNET MQTT已连接");

        mqtt_update_state(MQTT_STATE_CONNECTED);

        if (strlen(s_mqtt.topic_control) > 0) {
            esp_err_t sub_ret = mqtt_subscribe_device_control_topic(AI_MQTT_COMMON_QOS);
            if (sub_ret == ESP_OK) {
                ESP_LOGI(TAG, "自动订阅自身控制主题成功: %s", s_mqtt.topic_control);
            } else {
                ESP_LOGE(TAG, "自动订阅自身控制主题失败: %s", esp_err_to_name(sub_ret));
            }
        }

        if (strlen(s_mqtt.topic_post_reply) > 0) {
            esp_err_t sub_ret = onenet_subscribe_property_post_reply_topic(AI_MQTT_COMMON_QOS);
            if (sub_ret == ESP_OK) {
                ESP_LOGI(TAG, "自动订阅属性发布回复主题成功: %s", s_mqtt.topic_post_reply);
            } else {
                ESP_LOGE(TAG, "自动订阅属性发布回复主题失败: %s", esp_err_to_name(sub_ret));
            }
        }

        if (strlen(s_mqtt.topic_property_set) > 0) {
            esp_err_t sub_ret = onenet_subscribe_property_set_topic(AI_MQTT_COMMON_QOS);
            if (sub_ret == ESP_OK) {
                ESP_LOGI(TAG, "自动订阅属性设置主题成功: %s", s_mqtt.topic_property_set);
            } else {
                ESP_LOGE(TAG, "自动订阅属性设置主题失败: %s", esp_err_to_name(sub_ret));
            }
        }
        break;

    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "OneNET MQTT已断开");

        mqtt_update_state(MQTT_STATE_IDLE);
        break;

    case MQTT_EVENT_PUBLISHED:
        ESP_LOGI(TAG, "MQTT发布确认, msg_id=%d", event->msg_id);
        break;

    case MQTT_EVENT_SUBSCRIBED:
        ESP_LOGI(TAG, "MQTT订阅确认, msg_id=%d", event->msg_id);
        break;

    case MQTT_EVENT_UNSUBSCRIBED:
        ESP_LOGI(TAG, "MQTT取消订阅确认, msg_id=%d", event->msg_id);
        break;

    case MQTT_EVENT_DATA:
    {
        char topic_buf[MQTT_TOPIC_MAX_LEN] = {0};
        char data_buf[MQTT_RECV_BUF_MAX_LEN] = {0};

        int topic_copy_len = event->topic_len;
        int data_copy_len = event->data_len;

        if (topic_copy_len >= (int)sizeof(topic_buf)) {
            topic_copy_len = sizeof(topic_buf) - 1;
        }

        if (data_copy_len >= (int)sizeof(data_buf)) {
            data_copy_len = sizeof(data_buf) - 1;
        }

        if (event->topic && topic_copy_len > 0) {
            memcpy(topic_buf, event->topic, topic_copy_len);
            topic_buf[topic_copy_len] = '\0';
        }

        if (event->data && data_copy_len > 0) {
            memcpy(data_buf, event->data, data_copy_len);
            data_buf[data_copy_len] = '\0';
        }

        ESP_LOGI(TAG, "MQTT收到消息 topic=%s data=%s", topic_buf, data_buf);

        if (strcmp(topic_buf, s_mqtt.topic_post_reply) == 0) {
            ESP_LOGI(TAG, "收到OneNET属性发布回复: %s", data_buf);
        } else if (strcmp(topic_buf, s_mqtt.topic_property_set) == 0) {
            ESP_LOGI(TAG, "收到OneNET属性设置命令: %s", data_buf);
        } else if (strcmp(topic_buf, s_mqtt.topic_control) == 0) {
            ESP_LOGI(TAG, "收到自身控制消息: %s", data_buf);
        }

        if (system_event_group != NULL) {
            xEventGroupSetBits(system_event_group, EVENT_MQTT_MESSAGE_RECEIVED);
        }

        if (s_mqtt.msg_cb) {
            s_mqtt.msg_cb(topic_buf, data_buf, data_copy_len);
        }

        break;
    }

    case MQTT_EVENT_ERROR:
        ESP_LOGE(TAG, "MQTT错误");

        if (event->error_handle) {
            ESP_LOGE(TAG, "esp_tls_last_esp_err=0x%x",
                     event->error_handle->esp_tls_last_esp_err);
            ESP_LOGE(TAG, "esp_tls_stack_err=0x%x",
                     event->error_handle->esp_tls_stack_err);
            ESP_LOGE(TAG, "esp_transport_sock_errno=%d",
                     event->error_handle->esp_transport_sock_errno);
        }
        break;

    default:
        ESP_LOGD(TAG, "事件id=%" PRId32, event_id);
        break;
    }
}

void mqtt_register_message_callback(mqtt_message_callback_t cb)
{
    s_mqtt.msg_cb = cb;
}

void mqtt_client_init(void)
{
    static char token[ONENET_TOKEN_MAX_LEN] = {0};

    if (s_mqtt.client != NULL) {
        ESP_LOGW(TAG, "MQTT client already initialized");
        return;
    }

    memset(token, 0, sizeof(token));
    memset(s_mqtt.topic_control, 0, sizeof(s_mqtt.topic_control));
    memset(s_mqtt.topic_status, 0, sizeof(s_mqtt.topic_status));
    memset(s_mqtt.topic_post_reply, 0, sizeof(s_mqtt.topic_post_reply));
    memset(s_mqtt.topic_property_set, 0, sizeof(s_mqtt.topic_property_set));

    mqtt_make_control_topic(s_mqtt.topic_control,
                            sizeof(s_mqtt.topic_control), ONENET_DEVICE_NAME);
    mqtt_make_status_topic(s_mqtt.topic_status,
                           sizeof(s_mqtt.topic_status), ONENET_DEVICE_NAME);
    mqtt_make_onenet_property_post_reply_topic(s_mqtt.topic_post_reply,
                                               sizeof(s_mqtt.topic_post_reply));
    mqtt_make_onenet_property_set_topic(s_mqtt.topic_property_set,
                                        sizeof(s_mqtt.topic_property_set));

    dev_token_generate(token, sizeof(token),
                       ONENET_PRODUCT_ID, ONENET_DEVICE_NAME, ONENET_ACCESS_KEY);

    ESP_LOGI(TAG, "OneNET配置 client_id=%s username=%s",
             ONENET_DEVICE_NAME, ONENET_PRODUCT_ID);
    ESP_LOGI(TAG, "自身控制主题=%s", s_mqtt.topic_control);
    ESP_LOGI(TAG, "自身状态主题=%s", s_mqtt.topic_status);
    ESP_LOGI(TAG, "属性发布回复主题=%s", s_mqtt.topic_post_reply);
    ESP_LOGI(TAG, "属性设置主题=%s", s_mqtt.topic_property_set);

    esp_mqtt_client_config_t mqtt_cfg = {
        .broker = {
            .address = { .uri = ONENET_MQTT_URI },
        },
        .credentials = {
            .client_id = ONENET_DEVICE_NAME,
            .username = ONENET_PRODUCT_ID,
            .authentication = { .password = token },
        },
        .network = {
            .timeout_ms = 10000,
            .refresh_connection_after_ms = 0,
        },
        .session = {
            .keepalive = 60,
            .disable_clean_session = false,
        },
    };

    s_mqtt.client = esp_mqtt_client_init(&mqtt_cfg);
    if (s_mqtt.client == NULL) {
        ESP_LOGE(TAG, "esp_mqtt_client_init failed");
        return;
    }

    esp_mqtt_client_register_event(s_mqtt.client,
                                   ESP_EVENT_ANY_ID,
                                   mqtt_event_handler, NULL);

    mqtt_update_state(MQTT_STATE_IDLE);

    ESP_LOGI(TAG, "MQTT client init done");
}

void mqtt_client_connect(void)
{
    esp_err_t ret;

    if (!app_state_is_wifi_ready()) {
        ESP_LOGW(TAG, "WiFi not ready, skip MQTT connect");
        return;
    }

    if (s_mqtt.client == NULL) {
        ESP_LOGW(TAG, "MQTT client not initialized, init now");
        mqtt_client_init();

        if (s_mqtt.client == NULL) {
            ESP_LOGE(TAG, "MQTT client init failed, cannot connect");
            return;
        }
    }

    if (s_mqtt.state != MQTT_STATE_IDLE) {
        ESP_LOGI(TAG, "MQTT not idle (state=%s), skip", mqtt_state_name(s_mqtt.state));
        return;
    }

    mqtt_update_state(MQTT_STATE_CONNECTING);

    ret = esp_mqtt_client_start(s_mqtt.client);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_mqtt_client_start failed: %s", esp_err_to_name(ret));
        mqtt_update_state(MQTT_STATE_ERROR);
        return;
    }

    ESP_LOGI(TAG, "MQTT client start requested");
}

void mqtt_client_disconnect(void)
{
    if (s_mqtt.client == NULL) {
        return;
    }

    if (s_mqtt.state == MQTT_STATE_IDLE) {
        return;
    }

    esp_mqtt_client_stop(s_mqtt.client);

    mqtt_update_state(MQTT_STATE_IDLE);

    ESP_LOGW(TAG, "MQTT client stopped");
}

MQTT_STATE mqtt_client_get_state(void)
{
    return s_mqtt.state;
}

bool mqtt_client_publish(const char *topic, const char *message,
                         int qos, int retain)
{
    return mqtt_publish_raw(topic, message, qos, retain) == ESP_OK;
}

bool mqtt_client_subscribe_topic(const char *topic, int qos)
{
    int msg_id;

    if (!topic || topic[0] == '\0') {
        ESP_LOGE(TAG, "订阅主题为空");
        return false;
    }

    if (!s_mqtt.client || s_mqtt.state != MQTT_STATE_CONNECTED) {
        ESP_LOGW(TAG, "MQTT未连接，无法订阅 topic=%s", topic);
        return false;
    }

    msg_id = esp_mqtt_client_subscribe(s_mqtt.client, topic, qos);
    if (msg_id < 0) {
        ESP_LOGE(TAG, "订阅失败 topic=%s", topic);
        return false;
    }

    ESP_LOGI(TAG, "订阅成功 topic=%s msg_id=%d", topic, msg_id);

    return true;
}

bool mqtt_client_unsubscribe_topic(const char *topic)
{
    int msg_id;

    if (!topic || topic[0] == '\0') {
        ESP_LOGE(TAG, "取消订阅主题为空");
        return false;
    }

    if (!s_mqtt.client || s_mqtt.state != MQTT_STATE_CONNECTED) {
        ESP_LOGW(TAG, "MQTT未连接，无法取消订阅 topic=%s", topic);
        return false;
    }

    msg_id = esp_mqtt_client_unsubscribe(s_mqtt.client, topic);
    if (msg_id < 0) {
        ESP_LOGE(TAG, "取消订阅失败 topic=%s", topic);
        return false;
    }

    ESP_LOGI(TAG, "取消订阅成功 topic=%s msg_id=%d", topic, msg_id);

    return true;
}

esp_err_t mqtt_subscribe_device_control_topic(int qos)
{
    if (strlen(s_mqtt.topic_control) == 0) {
        ESP_LOGE(TAG, "自身控制主题为空");
        return ESP_ERR_INVALID_STATE;
    }

    if (!mqtt_client_subscribe_topic(s_mqtt.topic_control, qos)) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

esp_err_t mqtt_unsubscribe_device_control_topic(void)
{
    if (strlen(s_mqtt.topic_control) == 0) {
        ESP_LOGE(TAG, "自身控制主题为空");
        return ESP_ERR_INVALID_STATE;
    }

    if (!mqtt_client_unsubscribe_topic(s_mqtt.topic_control)) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

esp_err_t mqtt_publish_to_custom_topic(const char *topic,
                                       const char *payload,
                                       int qos, int retain)
{
    return mqtt_publish_raw(topic, payload, qos, retain);
}

esp_err_t mqtt_publish_control_to_device(const char *target_device_name,
                                         const char *payload,
                                         int qos, int retain)
{
    char topic[MQTT_TOPIC_MAX_LEN] = {0};

    if (!target_device_name || !payload) {
        return ESP_ERR_INVALID_ARG;
    }

    mqtt_make_control_topic(topic, sizeof(topic), target_device_name);

    return mqtt_publish_raw(topic, payload, qos, retain);
}

esp_err_t mqtt_publish_control_code_to_device(const char *target_device_name, int code)
{
    char payload[64] = {0};

    if (!target_device_name) {
        return ESP_ERR_INVALID_ARG;
    }

    snprintf(payload, sizeof(payload), "{\"code\":%d}", code);

    return mqtt_publish_control_to_device(target_device_name,
                                          payload, AI_MQTT_COMMON_QOS, 0);
}

esp_err_t mqtt_publish_device_status(const char *payload, int qos, int retain)
{
    if (strlen(s_mqtt.topic_status) == 0) {
        ESP_LOGE(TAG, "自身状态主题为空");
        return ESP_ERR_INVALID_STATE;
    }

    return mqtt_publish_raw(s_mqtt.topic_status, payload, qos, retain);
}

esp_err_t onenet_post_property_data(const char *data)
{
    char topic[MQTT_TOPIC_MAX_LEN] = {0};

    if (!data) {
        return ESP_ERR_INVALID_ARG;
    }

    mqtt_make_onenet_property_post_topic(topic, sizeof(topic));

    return mqtt_publish_raw(topic, data, AI_MQTT_COMMON_QOS, 0);
}

esp_err_t onenet_post_dp_json(const char *data)
{
    return onenet_post_property_data(data);
}

esp_err_t onenet_post_single_int_property(const char *identifier, int value)
{
    char payload[ONENET_PAYLOAD_MAX_LEN] = {0};
    int64_t now_ms = esp_timer_get_time() / 1000;

    if (!identifier || identifier[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    snprintf(payload, sizeof(payload),
             "{\"id\":\"%lld\",\"version\":\"1.0\",\"params\":{\"%s\":{\"value\":%d,\"time\":%lld}}}",
             (long long)now_ms, identifier, value, (long long)now_ms);

    return onenet_post_property_data(payload);
}
