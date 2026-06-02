#include "speech_internal.h"

#define TAG "SPEECH_OMNI"

TaskHandle_t g_omni_prepare_task_handle = NULL;

static esp_websocket_client_handle_t g_omni_client = NULL;
static SemaphoreHandle_t g_omni_mutex = NULL;
static volatile bool g_omni_preconnected = false;
static volatile bool g_omni_in_use = false;

volatile bool g_ws_connected = false;
volatile bool g_response_done = false;
volatile bool g_response_audio_done = false;
volatile bool g_response_started = false;
volatile bool g_server_speech_started = false;
volatile bool g_server_speech_stopped = false;
volatile bool g_input_audio_committed = false;
volatile bool g_has_audio_reply = false;
volatile uint32_t g_audio_delta_count = 0;
volatile uint32_t g_audio_delta_bytes = 0;

char g_last_user_asr[512];
char g_last_bot_asr[512];

static char *g_ws_msg_buf = NULL;
static size_t g_ws_msg_buf_size = 0;
static size_t g_ws_msg_len = 0;

static void ws_msg_buf_reset(void)
{
    if (g_ws_msg_buf != NULL) {
        free(g_ws_msg_buf);
        g_ws_msg_buf = NULL;
    }

    g_ws_msg_buf_size = 0;
    g_ws_msg_len = 0;
}

static bool ws_msg_buf_append(const char *data, size_t len, size_t total_len, size_t offset)
{
    size_t need_size;

    if (data == NULL || len == 0) {
        return false;
    }

    if (offset == 0) {
        if (g_ws_msg_buf != NULL) {
            free(g_ws_msg_buf);
            g_ws_msg_buf = NULL;
        }

        g_ws_msg_buf_size = total_len + 1;
        g_ws_msg_buf = (char *)malloc(g_ws_msg_buf_size);

        if (g_ws_msg_buf == NULL) {
            g_ws_msg_buf_size = 0;
            g_ws_msg_len = 0;
            return false;
        }

        g_ws_msg_len = 0;
    }

    if (g_ws_msg_buf == NULL) {
        return false;
    }

    need_size = offset + len + 1;

    if (need_size > g_ws_msg_buf_size) {
        char *new_buf = (char *)realloc(g_ws_msg_buf, need_size);

        if (new_buf == NULL) {
            ws_msg_buf_reset();
            return false;
        }

        g_ws_msg_buf = new_buf;
        g_ws_msg_buf_size = need_size;
    }

    memcpy(g_ws_msg_buf + offset, data, len);

    if (offset + len > g_ws_msg_len) {
        g_ws_msg_len = offset + len;
    }

    g_ws_msg_buf[g_ws_msg_len] = '\0';

    return true;
}

static void omni_lock_init_if_needed(void)
{
    if (g_omni_mutex == NULL) {
        g_omni_mutex = xSemaphoreCreateMutex();
    }
}

void omni_reset_turn_state(void)
{
    g_ws_connected = false;
    g_response_done = false;
    g_response_audio_done = false;
    g_response_started = false;
    g_server_speech_started = false;
    g_server_speech_stopped = false;
    g_input_audio_committed = false;
    g_has_audio_reply = false;
    g_audio_delta_count = 0;
    g_audio_delta_bytes = 0;

    memset(g_last_user_asr, 0, sizeof(g_last_user_asr));
    memset(g_last_bot_asr, 0, sizeof(g_last_bot_asr));

    ws_msg_buf_reset();
    omni_audio_delta_queue_reset();
    omni_pending_audio_reset();
}

static esp_err_t my_sntp_sync_time(void)
{
    esp_netif_t *netif;
    esp_netif_ip_info_t ip_info;
    time_t now;

    netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif == NULL) {
        ESP_LOGE(TAG, "未找到 WIFI_STA_DEF 网络接口");
        return ESP_FAIL;
    }

    memset(&ip_info, 0, sizeof(ip_info));
    esp_netif_get_ip_info(netif, &ip_info);

    if (ip_info.ip.addr == 0) {
        for (int i = 0; i < 30; i++) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            esp_netif_get_ip_info(netif, &ip_info);

            if (ip_info.ip.addr != 0) {
                break;
            }
        }

        if (ip_info.ip.addr == 0) {
            ESP_LOGE(TAG, "SNTP 同步前网络超时");
            return ESP_FAIL;
        }
    }

    sntp_setoperatingmode(SNTP_OPMODE_POLL);
    sntp_setservername(0, "ntp.aliyun.com");
    sntp_setservername(1, "ntp.tencent.com");
    sntp_init();

    for (int i = 0; i < 20; i++) {
        if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
            break;
        }

        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    now = time(NULL);

    if (now < TIME_VALID_EPOCH) {
        ESP_LOGE(TAG, "时间同步失败: %ld", (long)now);
        return ESP_FAIL;
    }

    return ESP_OK;
}

static esp_err_t ensure_time_ready(void)
{
    time_t now = time(NULL);

    if (now >= TIME_VALID_EPOCH) {
        return ESP_OK;
    }

    return my_sntp_sync_time();
}

static char *make_event_id(const char *prefix)
{
    char *buf = (char *)malloc(48);

    if (buf == NULL) {
        return NULL;
    }

    snprintf(buf, 48, "%s_%lu", prefix, (unsigned long)xTaskGetTickCount());

    return buf;
}

static esp_err_t ws_send_json(esp_websocket_client_handle_t client, cJSON *root)
{
    char *json_str;
    int ret;

    if (client == NULL || root == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    json_str = cJSON_PrintUnformatted(root);
    if (json_str == NULL) {
        return ESP_ERR_NO_MEM;
    }

    ret = esp_websocket_client_send_text(client,
                                         json_str,
                                         strlen(json_str),
                                         portMAX_DELAY);

    free(json_str);

    return ret < 0 ? ESP_FAIL : ESP_OK;
}

static esp_err_t omni_send_session_update(esp_websocket_client_handle_t client)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *session = cJSON_CreateObject();
    cJSON *modalities = cJSON_CreateArray();
    cJSON *turn_detection = cJSON_CreateObject();
    char *event_id = make_event_id("session_update");
    esp_err_t ret;

    if (root == NULL ||
        session == NULL ||
        modalities == NULL ||
        turn_detection == NULL ||
        event_id == NULL) {

        free(event_id);

        if (root != NULL) {
            cJSON_Delete(root);
        }

        if (session != NULL) {
            cJSON_Delete(session);
        }

        if (modalities != NULL) {
            cJSON_Delete(modalities);
        }

        if (turn_detection != NULL) {
            cJSON_Delete(turn_detection);
        }

        return ESP_ERR_NO_MEM;
    }

    cJSON_AddStringToObject(root, "event_id", event_id);
    cJSON_AddStringToObject(root, "type", "session.update");

    cJSON_AddItemToArray(modalities, cJSON_CreateString("text"));
    cJSON_AddItemToArray(modalities, cJSON_CreateString("audio"));

    cJSON_AddItemToObject(session, "modalities", modalities);
    cJSON_AddStringToObject(session, "voice", OMNI_VOICE);
    cJSON_AddStringToObject(session, "input_audio_format", "pcm");
    cJSON_AddStringToObject(session, "output_audio_format", "pcm");

    cJSON_AddStringToObject(
        session,
        "instructions",
        "你是设备语音助手。必须使用语音回答用户，回答简短、直接、口语化，不要只输出文字。");

    cJSON_AddStringToObject(turn_detection, "type", "server_vad");
    cJSON_AddNumberToObject(turn_detection, "threshold", OMNI_SERVER_VAD_THRESHOLD);
    cJSON_AddNumberToObject(turn_detection, "silence_duration_ms", OMNI_SERVER_VAD_SILENCE_MS);

    cJSON_AddItemToObject(session, "turn_detection", turn_detection);
    cJSON_AddItemToObject(root, "session", session);

    ret = ws_send_json(client, root);

    cJSON_Delete(root);
    free(event_id);

    return ret;
}

esp_err_t speech_omni_send_audio_append(esp_websocket_client_handle_t client,
                                        const int16_t *pcm,
                                        size_t sample_count)
{
    const uint8_t *pcm_bytes = (const uint8_t *)pcm;
    size_t pcm_len = sample_count * sizeof(int16_t);
    size_t out_len = ((pcm_len + 2) / 3) * 4 + 4;
    unsigned char *b64 = NULL;
    size_t b64_len = 0;
    cJSON *root = NULL;
    esp_err_t ret;

    if (client == NULL || pcm == NULL || sample_count == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    b64 = (unsigned char *)malloc(out_len);
    root = cJSON_CreateObject();

    if (b64 == NULL || root == NULL) {
        free(b64);

        if (root != NULL) {
            cJSON_Delete(root);
        }

        return ESP_ERR_NO_MEM;
    }

    if (app_base64_encode(pcm_bytes, pcm_len,
                          (char *)b64, &out_len) != 0) {
        free(b64);
        cJSON_Delete(root);
        return ESP_FAIL;
    }

    b64_len = out_len;

    b64[b64_len] = '\0';

    cJSON_AddStringToObject(root, "type", "input_audio_buffer.append");
    cJSON_AddStringToObject(root, "audio", (const char *)b64);

    ret = ws_send_json(client, root);

    free(b64);
    cJSON_Delete(root);

    return ret;
}

static void omni_handle_event_json(const char *json_str)
{
    cJSON *root = cJSON_Parse(json_str);
    cJSON *type;

    if (root == NULL) {
        return;
    }

    type = cJSON_GetObjectItem(root, "type");

    if (!cJSON_IsString(type) || type->valuestring == NULL) {
        cJSON_Delete(root);
        return;
    }

    if (strcmp(type->valuestring, "conversation.item.input_audio_transcription.completed") == 0) {
        cJSON *transcript = cJSON_GetObjectItem(root, "transcript");

        if (cJSON_IsString(transcript) && transcript->valuestring != NULL) {
            strncpy(g_last_user_asr, transcript->valuestring, sizeof(g_last_user_asr) - 1);
            g_last_user_asr[sizeof(g_last_user_asr) - 1] = '\0';

            ESP_LOGI(TAG, "用户语音识别: %s", g_last_user_asr);
        }

    } else if (strcmp(type->valuestring, "response.created") == 0) {
        g_response_started = true;

    } else if (strcmp(type->valuestring, "input_audio_buffer.speech_started") == 0) {
        g_server_speech_started = true;

    } else if (strcmp(type->valuestring, "input_audio_buffer.speech_stopped") == 0) {
        g_server_speech_stopped = true;

    } else if (strcmp(type->valuestring, "input_audio_buffer.committed") == 0) {
        g_input_audio_committed = true;

    } else if (strcmp(type->valuestring, "response.audio.delta") == 0) {
        cJSON *delta = cJSON_GetObjectItem(root, "delta");

        if (cJSON_IsString(delta) && delta->valuestring != NULL) {
            (void)omni_audio_delta_post_from_callback(delta->valuestring);
        }

    } else if (strcmp(type->valuestring, "response.audio.done") == 0) {
        g_response_audio_done = true;

    } else if (strcmp(type->valuestring, "response.audio_transcript.done") == 0) {
        cJSON *transcript = cJSON_GetObjectItem(root, "transcript");

        if (cJSON_IsString(transcript) && transcript->valuestring != NULL) {
            strncpy(g_last_bot_asr, transcript->valuestring, sizeof(g_last_bot_asr) - 1);
            g_last_bot_asr[sizeof(g_last_bot_asr) - 1] = '\0';

            ESP_LOGI(TAG, "机器人语音识别: %s", g_last_bot_asr);
        }

    } else if (strcmp(type->valuestring, "response.done") == 0) {
        g_response_done = true;

        ESP_LOGI(TAG,
                 "Omni 响应完成，音频包数=%lu 字节数=%lu",
                 (unsigned long)g_audio_delta_count,
                 (unsigned long)g_audio_delta_bytes);

    } else if (strcmp(type->valuestring, "error") == 0) {
        cJSON *error = cJSON_GetObjectItem(root, "error");
        cJSON *message = error ? cJSON_GetObjectItem(error, "message") : NULL;

        ESP_LOGE(TAG,
                 "Omni 服务器错误: %s",
                 (cJSON_IsString(message) && message->valuestring != NULL)
                    ? message->valuestring
                    : "未知错误");

        g_response_done = true;
    }

    cJSON_Delete(root);
}

static void websocket_event_handler(void *handler_args,
                                    esp_event_base_t base,
                                    int32_t event_id,
                                    void *event_data)
{
    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;

    (void)handler_args;
    (void)base;

    switch (event_id) {
        case WEBSOCKET_EVENT_CONNECTED:
            g_ws_connected = true;
            ESP_LOGI(TAG, "Omni WebSocket 已连接");
            break;

        case WEBSOCKET_EVENT_DATA:
            if (data != NULL && data->data_ptr != NULL && data->data_len > 0) {
                if (!ws_msg_buf_append((const char *)data->data_ptr,
                                       (size_t)data->data_len,
                                       (size_t)data->payload_len,
                                       (size_t)data->payload_offset)) {
                    ESP_LOGE(TAG, "追加 WebSocket 分片数据失败");
                    break;
                }

                if (((size_t)data->payload_offset + (size_t)data->data_len) >=
                    (size_t)data->payload_len) {
                    omni_handle_event_json(g_ws_msg_buf);
                    ws_msg_buf_reset();
                }
            }
            break;

        case WEBSOCKET_EVENT_ERROR:
            ESP_LOGE(TAG, "Omni WebSocket 错误");
            g_response_done = true;
            break;

        case WEBSOCKET_EVENT_CLOSED:
            ESP_LOGW(TAG, "Omni WebSocket 已关闭");
            g_ws_connected = false;
            g_response_done = true;
            break;

        default:
            break;
    }
}

esp_err_t speech_omni_connect_new(esp_websocket_client_handle_t *out_client)
{
    esp_websocket_client_config_t ws_cfg;
    char *headers;
    int i;

    if (out_client == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *out_client = NULL;

    if (ensure_time_ready() != ESP_OK) {
        return ESP_FAIL;
    }

    if (strcmp(OMNI_API_KEY, "PLEASE_REPLACE_WITH_YOUR_API_KEY") == 0) {
        ESP_LOGE(TAG, "OMNI_API_KEY 未配置");
        return ESP_FAIL;
    }

    size_t hdr_len = strlen("Authorization: Bearer ") + strlen(OMNI_API_KEY) + 4;
    headers = (char *)malloc(hdr_len);
    if (headers == NULL) {
        return ESP_ERR_NO_MEM;
    }

    snprintf(headers, hdr_len, "Authorization: Bearer %s\r\n", OMNI_API_KEY);

    memset(&ws_cfg, 0, sizeof(ws_cfg));

    ws_cfg.uri = OMNI_WS_URL;
    ws_cfg.buffer_size = 8192;
    ws_cfg.network_timeout_ms = 30000;
    ws_cfg.reconnect_timeout_ms = 5000;
    ws_cfg.pingpong_timeout_sec = 30;
    ws_cfg.headers = headers;
    ws_cfg.crt_bundle_attach = esp_crt_bundle_attach;
    ws_cfg.skip_cert_common_name_check = false;

    *out_client = esp_websocket_client_init(&ws_cfg);

    if (*out_client == NULL) {
        free(headers);
        return ESP_FAIL;
    }

    esp_websocket_register_events(*out_client,
                                  WEBSOCKET_EVENT_ANY,
                                  websocket_event_handler,
                                  NULL);

    g_ws_connected = false;

    if (esp_websocket_client_start(*out_client) != ESP_OK) {
        esp_websocket_client_destroy(*out_client);
        *out_client = NULL;
        free(headers);
        return ESP_FAIL;
    }

    for (i = 0; i < WS_CONNECT_WAIT_MS / 100; i++) {
        vTaskDelay(pdMS_TO_TICKS(100));

        if (g_ws_connected && esp_websocket_client_is_connected(*out_client)) {
            break;
        }
    }

    free(headers);

    if (*out_client == NULL || !esp_websocket_client_is_connected(*out_client)) {
        if (*out_client != NULL) {
            esp_websocket_client_destroy(*out_client);
            *out_client = NULL;
        }

        return ESP_FAIL;
    }

    return omni_send_session_update(*out_client);
}

esp_err_t speech_omni_acquire_client(esp_websocket_client_handle_t *out_client,
                                     bool *using_shared_client)
{
    esp_websocket_client_handle_t client = NULL;
    bool shared = false;

    if (out_client == NULL || using_shared_client == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *out_client = NULL;
    *using_shared_client = false;

    omni_lock_init_if_needed();

    if (xSemaphoreTake(g_omni_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
        if (g_omni_client != NULL &&
            g_omni_preconnected &&
            !g_omni_in_use &&
            esp_websocket_client_is_connected(g_omni_client)) {

            client = g_omni_client;
            g_omni_in_use = true;
            shared = true;
        }

        xSemaphoreGive(g_omni_mutex);
    }

    if (client == NULL) {
        if (speech_omni_connect_new(&client) != ESP_OK) {
            ESP_LOGE(TAG, "Omni 连接失败");
            return ESP_FAIL;
        }
    }

    *out_client = client;
    *using_shared_client = shared;

    return ESP_OK;
}

void speech_omni_release_used_client(esp_websocket_client_handle_t client,
                                     bool using_shared_client)
{
    if (using_shared_client) {
        if (xSemaphoreTake(g_omni_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
            g_omni_in_use = false;

            if (client == NULL || !esp_websocket_client_is_connected(client)) {
                if (g_omni_client != NULL) {
                    esp_websocket_client_destroy(g_omni_client);
                }

                g_omni_client = NULL;
                g_omni_preconnected = false;
                g_omni_in_use = false;
            }

            xSemaphoreGive(g_omni_mutex);
        }
    } else if (client != NULL) {
        if (esp_websocket_client_is_connected(client)) {
            esp_websocket_client_close(client, portMAX_DELAY);
        }

        esp_websocket_client_destroy(client);
    }
}

static void omni_prepare_task(void *pvParameters)
{
    esp_websocket_client_handle_t client = NULL;

    (void)pvParameters;

    omni_lock_init_if_needed();

    if (xSemaphoreTake(g_omni_mutex, pdMS_TO_TICKS(1000)) != pdTRUE) {
        g_omni_prepare_task_handle = NULL;
        vTaskDelete(NULL);
        return;
    }

    if (g_omni_client != NULL && g_omni_preconnected) {
        xSemaphoreGive(g_omni_mutex);
        g_omni_prepare_task_handle = NULL;
        vTaskDelete(NULL);
        return;
    }

    xSemaphoreGive(g_omni_mutex);

    omni_reset_turn_state();

    if (speech_omni_connect_new(&client) == ESP_OK && client != NULL) {
        if (xSemaphoreTake(g_omni_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
            g_omni_client = client;
            g_omni_preconnected = true;
            g_omni_in_use = false;
            xSemaphoreGive(g_omni_mutex);

            ESP_LOGI(TAG, "Omni 预连接成功");
        } else {
            if (esp_websocket_client_is_connected(client)) {
                esp_websocket_client_close(client, portMAX_DELAY);
            }

            esp_websocket_client_destroy(client);
        }
    } else {
        ESP_LOGW(TAG,
                 "Omni 预连接失败，%d ms 后可重试",
                 OMNI_PRECONNECT_RETRY_DELAY_MS);

        vTaskDelay(pdMS_TO_TICKS(OMNI_PRECONNECT_RETRY_DELAY_MS));
    }

    g_omni_prepare_task_handle = NULL;

    notify_voice_wakeup_request_after_monitor();

    vTaskDelete(NULL);
}

void speech_omni_prepare_connection_async(void)
{
#if !OMNI_PRECONNECT_ENABLE
    ESP_LOGW(TAG, "Omni 预连接被配置关闭");
    return;
#else
    omni_lock_init_if_needed();

    if (g_omni_prepare_task_handle != NULL) {
        ESP_LOGW(TAG, "Omni 预连接任务已在运行");
        return;
    }

    if (speech_omni_is_preconnected()) {
        ESP_LOGI(TAG, "Omni 已经预连接");
        return;
    }

    if (xTaskCreatePinnedToCore(omni_prepare_task,
                                "omni_prepare_task",
                                OMNI_PREPARE_TASK_STACK_SIZE,
                                NULL,
                                4,
                                &g_omni_prepare_task_handle,
                                0) != pdPASS) {
        ESP_LOGE(TAG,
                 "创建 Omni 预连接任务失败 total_free=%lu internal_free=%lu internal_largest=%lu psram_free=%lu",
                 (unsigned long)esp_get_free_heap_size(),
                 (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));

        g_omni_prepare_task_handle = NULL;
    }
#endif
}

bool speech_omni_is_preconnected(void)
{
    bool ready = false;

    omni_lock_init_if_needed();

    if (g_omni_mutex == NULL) {
        return false;
    }

    if (xSemaphoreTake(g_omni_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
        ready = (g_omni_client != NULL &&
                 g_omni_preconnected &&
                 !g_omni_in_use &&
                 esp_websocket_client_is_connected(g_omni_client));

        xSemaphoreGive(g_omni_mutex);
    }

    return ready;
}

void speech_omni_release_connection(void)
{
    esp_websocket_client_handle_t client = NULL;

    omni_lock_init_if_needed();

    if (g_omni_mutex == NULL) {
        return;
    }

    if (xSemaphoreTake(g_omni_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
#if OMNI_PRECONNECT_ENABLE && OMNI_KEEP_PRECONNECTED_AFTER_CONVERSATION
        if (g_omni_client != NULL && esp_websocket_client_is_connected(g_omni_client)) {
            g_omni_preconnected = true;
            g_omni_in_use = false;

            ESP_LOGI(TAG, "保留 Omni 预连接，返回唤醒监听时可直接复用");

            xSemaphoreGive(g_omni_mutex);
            return;
        }
#endif

        client = g_omni_client;
        g_omni_client = NULL;
        g_omni_preconnected = false;
        g_omni_in_use = false;

        xSemaphoreGive(g_omni_mutex);
    }

    if (client != NULL) {
        if (esp_websocket_client_is_connected(client)) {
            esp_websocket_client_close(client, portMAX_DELAY);
        }

        esp_websocket_client_destroy(client);

        ESP_LOGW(TAG, "WebSocket 连接已释放");
    }
}
