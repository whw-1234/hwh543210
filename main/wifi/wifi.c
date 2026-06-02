#include "wifi.h"
#include "app_state.h"

#include "esp_log.h"
#include "esp_netif_ip_addr.h"

#define TAG "WIFI"

/*
 * 所有 WiFi 模块内部状态收拢到一个结构体。
 * 替代原来的 8 个 static 全局变量。
 */
typedef struct {
    WIFI_STATE state;       /* 唯一的状态源 */
    bool started;           /* esp_wifi_start() 是否成功 */
    int retry_count;
    char ip[16];
    esp_netif_t *sta_netif;
} wifi_context_t;

static wifi_context_t s_wifi = {
    .state = WIFI_STATE_DISCONNECTED,
    .started = false,
    .retry_count = 0,
    .ip = {0},
    .sta_netif = NULL,
};

const char *wifi_state_name(WIFI_STATE state)
{
    switch (state) {
        case WIFI_STATE_DISCONNECTED:
            return "DISCONNECTED";

        case WIFI_STATE_CONNECTING:
            return "CONNECTING";

        case WIFI_STATE_CONNECTED:
            return "CONNECTED";

        case WIFI_STATE_GOT_IP:
            return "GOT_IP";

        default:
            return "UNKNOWN";
    }
}

/*
 * 状态机核心：更新内部状态并通知业务层。
 *
 * 原来通过回调 + system_event_group 间接通知。
 * 现在直接调用 app_state_dispatch()，去掉中间层。
 */
static void wifi_update_state(WIFI_STATE new_state)
{
    if (s_wifi.state == new_state) {
        return;
    }

    s_wifi.state = new_state;

    ESP_LOGI(TAG, "state -> %s", wifi_state_name(new_state));

    switch (new_state) {
        case WIFI_STATE_GOT_IP:
            app_state_dispatch(APP_EVT_WIFI_CONNECTED);
            break;

        case WIFI_STATE_DISCONNECTED:
            app_state_dispatch(APP_EVT_WIFI_DISCONNECTED);
            break;

        case WIFI_STATE_CONNECTING:
            app_state_dispatch(APP_EVT_WIFI_CONNECTING);
            break;

        case WIFI_STATE_CONNECTED:
        default:
            break;
    }
}

static void wifi_event_handler(void *arg,
                               esp_event_base_t event_base,
                               int32_t event_id,
                               void *event_data)
{
    (void)arg;

    if (event_base == WIFI_EVENT) {
        switch (event_id) {
            case WIFI_EVENT_STA_START:
                ESP_LOGI(TAG, "WIFI_EVENT_STA_START");
                break;

            case WIFI_EVENT_STA_CONNECTED:
                ESP_LOGI(TAG, "WIFI_EVENT_STA_CONNECTED");

                /*
                 * 这里只代表已经连接到 AP。
                 * 真正可以启动 TCP 的时机是 IP_EVENT_STA_GOT_IP。
                 */
                wifi_update_state(WIFI_STATE_CONNECTED);
                break;

            case WIFI_EVENT_STA_DISCONNECTED:
                ESP_LOGW(TAG, "WIFI_EVENT_STA_DISCONNECTED");

                s_wifi.ip[0] = '\0';

                wifi_update_state(WIFI_STATE_DISCONNECTED);

                if (s_wifi.retry_count < MAX_CONNECT_RETRY) {
                    esp_err_t err = esp_wifi_connect();

                    if (err == ESP_OK) {
                        s_wifi.retry_count++;

                        wifi_update_state(WIFI_STATE_CONNECTING);

                        ESP_LOGI(TAG,
                                 "reconnecting, retry=%d/%d",
                                 s_wifi.retry_count,
                                 MAX_CONNECT_RETRY);
                    } else {
                        ESP_LOGE(TAG,
                                 "esp_wifi_connect failed: %s",
                                 esp_err_to_name(err));
                    }
                } else {
                    ESP_LOGE(TAG, "WiFi reconnect reached max retry");
                }
                break;

            default:
                break;
        }

        return;
    }

    if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;

        if (event != NULL) {
            snprintf(s_wifi.ip,
                     sizeof(s_wifi.ip),
                     IPSTR,
                     IP2STR(&event->ip_info.ip));
        }

        ESP_LOGI(TAG, "got ip: %s", s_wifi.ip);

        s_wifi.retry_count = 0;

        wifi_update_state(WIFI_STATE_GOT_IP);
    }
}

void wifi_manager_init(void)
{
    esp_err_t err;

    err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(err);
    }

    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(err);
    }

    if (s_wifi.sta_netif == NULL) {
        s_wifi.sta_netif = esp_netif_create_default_wifi_sta();
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();

    err = esp_wifi_init(&cfg);
    if (err != ESP_OK && err != ESP_ERR_WIFI_INIT_STATE) {
        ESP_ERROR_CHECK(err);
    }

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT,
                                               ESP_EVENT_ANY_ID,
                                               &wifi_event_handler,
                                               NULL));

    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT,
                                               IP_EVENT_STA_GOT_IP,
                                               &wifi_event_handler,
                                               NULL));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));

    err = esp_wifi_start();

    if (err == ESP_OK ||
        err == ESP_ERR_WIFI_CONN ||
        err == ESP_ERR_WIFI_STATE) {
        s_wifi.started = true;
    } else {
        ESP_ERROR_CHECK(err);
    }

    wifi_update_state(WIFI_STATE_DISCONNECTED);

    ESP_LOGI(TAG, "wifi manager init done");
}

esp_err_t wifi_manager_connect(const char *ssid, const char *password)
{
    wifi_config_t wifi_config = {0};
    esp_err_t err;

    if (ssid == NULL || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    if (password == NULL) {
        password = "";
    }

    if (!s_wifi.started) {
        ESP_LOGW(TAG, "WiFi is not started");
        return ESP_ERR_WIFI_NOT_INIT;
    }

    if (s_wifi.state != WIFI_STATE_DISCONNECTED) {
        ESP_LOGW(TAG, "WiFi already in state %s", wifi_state_name(s_wifi.state));
        return ESP_ERR_WIFI_STATE;
    }

    s_wifi.retry_count = 0;
    s_wifi.ip[0] = '\0';

    snprintf((char *)wifi_config.sta.ssid,
             sizeof(wifi_config.sta.ssid),
             "%s",
             ssid);

    snprintf((char *)wifi_config.sta.password,
             sizeof(wifi_config.sta.password),
             "%s",
             password);

    if (password[0] == '\0') {
        wifi_config.sta.threshold.authmode = WIFI_AUTH_OPEN;
    } else {
        wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    }

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));

    err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG,
                 "esp_wifi_set_config failed: %s",
                 esp_err_to_name(err));
        return err;
    }

    err = esp_wifi_connect();

    if (err == ESP_OK) {
        wifi_update_state(WIFI_STATE_CONNECTING);

        ESP_LOGI(TAG, "connecting to ssid: %s", ssid);
    } else {
        ESP_LOGE(TAG,
                 "esp_wifi_connect failed: %s",
                 esp_err_to_name(err));
    }

    return err;
}

esp_err_t wifi_manager_disconnect(void)
{
    esp_err_t err = esp_wifi_disconnect();

    s_wifi.ip[0] = '\0';

    wifi_update_state(WIFI_STATE_DISCONNECTED);

    return err;
}

WIFI_STATE wifi_manager_get_state(void)
{
    return s_wifi.state;
}

const char *wifi_manager_get_ip(void)
{
    return s_wifi.ip;
}
