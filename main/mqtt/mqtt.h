#pragma once
#include "header.h"
#include <stdbool.h>
#include <stdint.h>
#include "mqtt_client.h"
#include "esp_event.h"
#include "freertos/event_groups.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ONENET_PRODUCT_ID   "F9xo3K4rRE"
#define ONENET_DEVICE_NAME  "esp32-hwh"
#define ONENET_ACCESS_KEY   "JxmpuQ8DucVrEbnfC21TiwVzBcd1CdW3KXdbHwGTrbU="

// #define ONENET_MQTT_URI   "mqtts://studio-mqtts.heclouds.com:8883"
#define ONENET_MQTT_URI     "mqtt://studio-mqtt.heclouds.com:1883"

#define MQTT_TOPIC_MAX_LEN      128
#define ONENET_TOKEN_MAX_LEN    256
#define ONENET_PAYLOAD_MAX_LEN  256
#define MQTT_RECV_BUF_MAX_LEN   256

#define AI_MQTT_CONTROL_TOPIC_FMT  "/ai_center/%s/%s/control"
#define AI_MQTT_STATUS_TOPIC_FMT   "/ai_center/%s/%s/status"
#define AI_MQTT_COMMON_QOS         1

/*
 * MQTT 内部状态机（4 状态）。
 *
 * 与 app_state 的 mqtt_conn_state_t 对应但更细：
 *   MQTT_STATE_IDLE       — 未启动（app_state: MQTT_DISCONNECTED）
 *   MQTT_STATE_CONNECTING — 已调用 start，等待 CONNACK（app_state: MQTT_CONNECTING）
 *   MQTT_STATE_CONNECTED  — 已收到 CONNACK（app_state: MQTT_CONNECTED）
 *   MQTT_STATE_ERROR      — start 失败（app_state: MQTT_DISCONNECTED）
 */
typedef enum {
    MQTT_STATE_IDLE = 0,
    MQTT_STATE_CONNECTING,
    MQTT_STATE_CONNECTED,
    MQTT_STATE_ERROR
} MQTT_STATE;

typedef void (*mqtt_message_callback_t)(const char *topic, const char *data, int data_len);

void mqtt_client_init(void);
void mqtt_client_connect(void);
void mqtt_client_disconnect(void);

bool mqtt_client_publish(const char *topic, const char *message, int qos, int retain);
bool mqtt_client_subscribe_topic(const char *topic, int qos);
bool mqtt_client_unsubscribe_topic(const char *topic);

MQTT_STATE mqtt_client_get_state(void);
const char *mqtt_state_name(MQTT_STATE state);

void mqtt_register_message_callback(mqtt_message_callback_t cb);

const char *mqtt_get_self_control_topic(void);
const char *mqtt_get_self_status_topic(void);
const char *mqtt_get_onenet_property_post_reply_topic(void);
const char *mqtt_get_onenet_property_set_topic(void);

esp_err_t mqtt_subscribe_device_control_topic(int qos);
esp_err_t mqtt_unsubscribe_device_control_topic(void);

esp_err_t onenet_subscribe_property_post_reply_topic(int qos);
esp_err_t onenet_subscribe_property_set_topic(int qos);

esp_err_t mqtt_publish_to_custom_topic(const char *topic, const char *payload, int qos, int retain);
esp_err_t mqtt_publish_control_to_device(const char *target_device_name,
                                         const char *payload,
                                         int qos,
                                         int retain);
esp_err_t mqtt_publish_control_code_to_device(const char *target_device_name, int code);
esp_err_t mqtt_publish_device_status(const char *payload, int qos, int retain);

esp_err_t onenet_post_property_data(const char *data);
esp_err_t onenet_post_dp_json(const char *data);
esp_err_t onenet_post_single_int_property(const char *identifier, int value);

#ifdef __cplusplus
}
#endif