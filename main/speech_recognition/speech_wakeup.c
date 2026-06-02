#include "speech_internal.h"

#define TAG "SPEECH_WAKEUP"

TaskHandle_t g_voice_wakeup_task_handle = NULL;

void start_voice_wakeup_task(void)
{
    BaseType_t ret;

#if MIC_RAW_MONITOR_ENABLE
    if (!g_mic_raw_monitor_done) {
        ESP_LOGW(TAG, "先运行麦克风原始数据检测，检测结束后再启动语音唤醒任务");
        start_mic_raw_monitor_task();
        return;
    }
#endif

#if VOICE_WAKEUP_WAIT_OMNI_PRECONNECT
    if (!speech_omni_is_preconnected()) {
        ESP_LOGW(TAG, "Omni 尚未预连接，先启动预连接任务");
        speech_omni_prepare_connection_async();
        return;
    }
#endif

    if (g_voice_wakeup_task_handle != NULL) {
        ESP_LOGW(TAG, "语音唤醒任务已在运行");
        return;
    }

    ESP_LOGI(TAG, "启动语音唤醒任务");
    speech_stream_log_heap("before_create_voice_wakeup");

    ret = xTaskCreatePinnedToCore(voice_wakeup_task,
                                  "voice_wakeup",
                                  VOICE_WAKEUP_TASK_STACK_SIZE,
                                  NULL,
                                  5,
                                  &g_voice_wakeup_task_handle,
                                  0);

    if (ret != pdPASS) {
        ESP_LOGE(TAG,
                 "创建语音唤醒任务失败 ret=%ld stack=%u total_free=%lu internal_free=%lu internal_largest=%lu psram_free=%lu",
                 (long)ret,
                 (unsigned int)VOICE_WAKEUP_TASK_STACK_SIZE,
                 (unsigned long)esp_get_free_heap_size(),
                 (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));

        g_voice_wakeup_task_handle = NULL;
        return;
    }

    ESP_LOGI(TAG,
             "语音唤醒任务创建成功 handle=%p stack=%u",
             g_voice_wakeup_task_handle,
             (unsigned int)VOICE_WAKEUP_TASK_STACK_SIZE);
}

void voice_wakeup_task(void *pvParameters)
{
    srmodel_list_t *models = NULL;
    char *wn_name = NULL;
    afe_config_t *afe_config = NULL;
    const esp_afe_sr_iface_t *afe_handle = NULL;
    esp_afe_sr_data_t *afe_data = NULL;

    int feed_chunksize = 0;
    int feed_nch = 0;

    int16_t *mic_buffer = NULL;
    int16_t *feed_buff = NULL;

    bool wake_detected = false;
    int chunk_count = 0;

    esp_err_t mic_ret;

    (void)pvParameters;

    ESP_LOGI(TAG, "语音唤醒任务启动");
    speech_stream_log_heap("voice_wakeup_start");

    if (i2s_rx_handle == NULL) {
        ESP_LOGI(TAG, "麦克风未初始化，开始 micro_init");

        if (micro_init() != ESP_OK) {
            ESP_LOGE(TAG, "麦克风初始化失败，语音唤醒任务退出");
            goto cleanup;
        }
    }

    models = esp_srmodel_init(MODEL_DIR);
    if (models == NULL) {
        ESP_LOGE(TAG, "esp_srmodel_init 失败");
        goto cleanup;
    }

    wn_name = esp_srmodel_filter(models, ESP_WN_PREFIX, NULL);
    if (wn_name == NULL) {
        ESP_LOGE(TAG, "未找到 WakeNet 模型");
        goto cleanup;
    }

    ESP_LOGI(TAG, "使用 WakeNet 模型: %s", wn_name);

    afe_config = afe_config_init("M", models, AFE_TYPE_SR, AFE_MODE_LOW_COST);
    if (afe_config == NULL) {
        ESP_LOGE(TAG, "afe_config_init 失败");
        goto cleanup;
    }

    afe_config->wakenet_init = true;
    afe_config->wakenet_model_name = wn_name;
    afe_config->aec_init = false;
    afe_config->se_init = false;
    afe_config->vad_init = false;

    afe_handle = esp_afe_handle_from_config(afe_config);
    if (afe_handle == NULL) {
        ESP_LOGE(TAG, "esp_afe_handle_from_config 失败");
        goto cleanup;
    }

    afe_data = afe_handle->create_from_config(afe_config);
    if (afe_data == NULL) {
        ESP_LOGE(TAG, "AFE create_from_config 失败");
        goto cleanup;
    }

    feed_chunksize = afe_handle->get_feed_chunksize(afe_data);
    feed_nch = afe_handle->get_feed_channel_num(afe_data);

    ESP_LOGI(TAG,
             "WakeNet AFE ready feed_chunksize=%d feed_nch=%d",
             feed_chunksize,
             feed_nch);

    if (feed_chunksize <= 0 || feed_nch <= 0) {
        ESP_LOGE(TAG, "WakeNet AFE 参数异常");
        goto cleanup;
    }

    mic_buffer = (int16_t *)malloc(feed_chunksize * sizeof(int16_t));
    feed_buff = (int16_t *)malloc(feed_chunksize * feed_nch * sizeof(int16_t));

    if (mic_buffer == NULL || feed_buff == NULL) {
        ESP_LOGE(TAG, "WakeNet 音频缓冲区分配失败");
        goto cleanup;
    }

    for (int i = 0; i < 3; i++) {
        mic_ret = micro_read(mic_buffer, feed_chunksize);

        mic_debug_log_frame("wakeup_warmup",
                            mic_ret,
                            mic_ret == ESP_OK ? mic_buffer : NULL,
                            mic_ret == ESP_OK ? feed_chunksize : 0,
                            false,
                            false);
    }

    ESP_LOGI(TAG, "开始监听唤醒词");

    while (!wake_detected) {
        afe_fetch_result_t *res = NULL;

        mic_ret = micro_read(mic_buffer, feed_chunksize);

        if (mic_ret != ESP_OK) {
            mic_debug_log_frame("wakeup", mic_ret, NULL, 0, false, false);
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        for (int i = 0; i < feed_chunksize; i++) {
            feed_buff[i * feed_nch] = mic_buffer[i];

            for (int ch = 1; ch < feed_nch; ch++) {
                feed_buff[i * feed_nch + ch] = 0;
            }
        }

        afe_handle->feed(afe_data, feed_buff);
        res = afe_handle->fetch(afe_data);

        chunk_count++;

        if ((chunk_count % 100) == 0) {
            ESP_LOGI(TAG, "WakeNet 监听中 chunk=%d", chunk_count);
        }

        if (res != NULL && res->wakeup_state == WAKENET_DETECTED) {
            ESP_LOGW(TAG, "检测到唤醒词");

            wake_detected = true;

            /*
             * 关键修改：这里只投递唤醒事件，不直接调用 start_realtime_speech_recognition_task()。
             * 实时对话任务由 main/app_state 根据 EVENT_VOICE_WAKEUP_DETECTED 统一启动。
             */
            speech_post_event(EVENT_VOICE_WAKEUP_DETECTED);

            break;
        }
    }

cleanup:
    if (afe_handle != NULL && afe_data != NULL) {
        afe_handle->destroy(afe_data);
    }

    if (afe_config != NULL) {
        afe_config_free(afe_config);
    }

    if (models != NULL) {
        esp_srmodel_deinit(models);
    }

    if (mic_buffer != NULL) {
        free(mic_buffer);
    }

    if (feed_buff != NULL) {
        free(feed_buff);
    }

    g_voice_wakeup_task_handle = NULL;

    ESP_LOGI(TAG, "语音唤醒任务退出");

    vTaskDelete(NULL);
}
