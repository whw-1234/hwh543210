#include "app_ui_command.h"

#include <string.h>
#include <stdio.h>

#include "header.h"
#include "tcp.h"
#include "mqtt.h"

#include "esp_log.h"

#define TAG "APP_UI_CMD"

#define APP_UI_CMD_QUEUE_LEN 8
#define APP_UI_CMD_TEXT_MAX 512

typedef enum {
    APP_UI_CMD_NONE = 0,
    APP_UI_CMD_CONNECT_TCP,
    APP_UI_CMD_START_OTA,
    APP_UI_CMD_REPORT_LED,
    APP_UI_CMD_REPORT_AIR,
} app_ui_cmd_type_t;

typedef struct {
    app_ui_cmd_type_t type;
    char text[APP_UI_CMD_TEXT_MAX];
} app_ui_cmd_msg_t;

extern char g_tcp_server_ip[16];
extern char ota_firmware_url[512];
extern EventGroupHandle_t system_event_group;

static QueueHandle_t s_app_ui_cmd_queue = NULL;
static TaskHandle_t s_app_ui_cmd_task_handle = NULL;

static void app_ui_cmd_worker_task(void *arg);

static void app_ui_cmd_init_once(void)
{
    if (s_app_ui_cmd_queue == NULL) {
        s_app_ui_cmd_queue = xQueueCreate(APP_UI_CMD_QUEUE_LEN, sizeof(app_ui_cmd_msg_t));
        if (s_app_ui_cmd_queue == NULL) {
            ESP_LOGE(TAG, "create app ui command queue failed");
            return;
        }
    }

    if (s_app_ui_cmd_task_handle == NULL) {
        BaseType_t ret = xTaskCreatePinnedToCore(
            app_ui_cmd_worker_task,
            "app_ui_cmd_worker",
            8192,
            NULL,
            4,
            &s_app_ui_cmd_task_handle,
            0
        );

        if (ret != pdPASS) {
            ESP_LOGE(TAG, "create app ui command worker failed");
            s_app_ui_cmd_task_handle = NULL;
        }
    }
}

static void app_ui_cmd_post(app_ui_cmd_type_t type, const char *text)
{
    app_ui_cmd_msg_t msg;

    app_ui_cmd_init_once();

    if (s_app_ui_cmd_queue == NULL) {
        ESP_LOGE(TAG, "command queue is NULL");
        return;
    }

    memset(&msg, 0, sizeof(msg));
    msg.type = type;

    if (text != NULL) {
        strncpy(msg.text, text, sizeof(msg.text) - 1);
        msg.text[sizeof(msg.text) - 1] = '\0';
    }

    if (xQueueSend(s_app_ui_cmd_queue, &msg, 0) != pdTRUE) {
        ESP_LOGW(TAG, "command queue full, drop cmd=%d", (int)type);
    }
}

void app_ui_cmd_connect_tcp(const char *ip)
{
    app_ui_cmd_post(APP_UI_CMD_CONNECT_TCP, ip);
}

void app_ui_cmd_start_ota(const char *url)
{
    app_ui_cmd_post(APP_UI_CMD_START_OTA, url);
}

void app_ui_cmd_report_led(const char *state)
{
    app_ui_cmd_post(APP_UI_CMD_REPORT_LED, state);
}

void app_ui_cmd_report_air(const char *state)
{
    app_ui_cmd_post(APP_UI_CMD_REPORT_AIR, state);
}

static void app_ui_cmd_handle_connect_tcp(const char *ip)
{
    if (ip == NULL || ip[0] == '\0') {
        ESP_LOGW(TAG, "tcp ip empty");
        return;
    }

    if (strlen(ip) >= sizeof(g_tcp_server_ip)) {
        ESP_LOGW(TAG, "tcp ip too long: %s", ip);
        return;
    }

    memset(g_tcp_server_ip, 0, sizeof(g_tcp_server_ip));
    strncpy(g_tcp_server_ip, ip, sizeof(g_tcp_server_ip) - 1);
    g_tcp_server_ip[sizeof(g_tcp_server_ip) - 1] = '\0';

    ESP_LOGI(TAG, "try connect TCP server: %s", g_tcp_server_ip);

    if (tcp_client_get_state() == TCP_STATE_CONNECTED ||
        tcp_client_get_state() == TCP_STATE_CONNECTING) {
        tcp_client_disconnect();
        vTaskDelay(pdMS_TO_TICKS(200));
    }

    if (tcp_client_connect(g_tcp_server_ip, TCP_SERVER_PORT)) {
        ESP_LOGI(TAG, "TCP connect success: %s:%d", g_tcp_server_ip, TCP_SERVER_PORT);
        tcp_server_ip_save_to_nvs(g_tcp_server_ip);
    } else {
        ESP_LOGE(TAG, "TCP connect failed: %s:%d", g_tcp_server_ip, TCP_SERVER_PORT);
    }
}

static void app_ui_cmd_handle_start_ota(const char *url)
{
    if (url == NULL || url[0] == '\0') {
        ESP_LOGW(TAG, "OTA url empty");
        return;
    }

    if (strlen(url) >= sizeof(ota_firmware_url)) {
        ESP_LOGW(TAG, "OTA url too long");
        return;
    }

    memset(ota_firmware_url, 0, sizeof(ota_firmware_url));
    strncpy(ota_firmware_url, url, sizeof(ota_firmware_url) - 1);
    ota_firmware_url[sizeof(ota_firmware_url) - 1] = '\0';

    ESP_LOGI(TAG, "OTA start requested, url=%s", ota_firmware_url);

    if (system_event_group != NULL) {
        xEventGroupSetBits(system_event_group, EVENT_OTA_START);
    } else {
        ESP_LOGE(TAG, "system_event_group is NULL");
    }
}

static void app_ui_cmd_handle_report_led(const char *state)
{
    int value = 0;

    if (state != NULL && strcmp(state, "on") == 0) {
        value = 1;
    }

    esp_err_t ret = onenet_post_single_int_property("led", value);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "led property report ok, state=%s value=%d",
                 state ? state : "null", value);
    } else {
        ESP_LOGE(TAG, "led property report failed, state=%s value=%d err=%s",
                 state ? state : "null",
                 value,
                 esp_err_to_name(ret));
    }
}

static void app_ui_cmd_handle_report_air(const char *state)
{
    char payload[128] = {0};

    int len = snprintf(payload,
                       sizeof(payload),
                       "{\"module\":\"air\",\"value\":\"%s\"}",
                       state ? state : "unknown");

    if (len < 0 || len >= (int)sizeof(payload)) {
        ESP_LOGE(TAG, "air payload too long");
        return;
    }

    esp_err_t ret = mqtt_publish_device_status(payload, AI_MQTT_COMMON_QOS, 0);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "air status publish ok: %s", payload);
    } else {
        ESP_LOGE(TAG, "air status publish failed: %s", esp_err_to_name(ret));
    }
}

static void app_ui_cmd_worker_task(void *arg)
{
    app_ui_cmd_msg_t msg;

    (void)arg;

    ESP_LOGI(TAG, "app ui command worker started");

    while (1) {
        if (xQueueReceive(s_app_ui_cmd_queue, &msg, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        switch (msg.type) {
            case APP_UI_CMD_CONNECT_TCP:
                app_ui_cmd_handle_connect_tcp(msg.text);
                break;

            case APP_UI_CMD_START_OTA:
                app_ui_cmd_handle_start_ota(msg.text);
                break;

            case APP_UI_CMD_REPORT_LED:
                app_ui_cmd_handle_report_led(msg.text);
                break;

            case APP_UI_CMD_REPORT_AIR:
                app_ui_cmd_handle_report_air(msg.text);
                break;

            default:
                ESP_LOGW(TAG, "unknown ui command: %d", (int)msg.type);
                break;
        }
    }
}