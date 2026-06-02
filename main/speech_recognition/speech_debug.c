#include "speech_internal.h"

#define TAG "SPEECH_DEBUG"

TaskHandle_t g_mic_raw_monitor_task_handle = NULL;
volatile bool g_mic_raw_monitor_done = false;

void speech_post_event(EventBits_t bits)
{
    if (system_event_group != NULL) {
        xEventGroupSetBits(system_event_group, bits);
    } else {
        ESP_LOGE(TAG, "system_event_group is NULL, event=0x%lx", (unsigned long)bits);
    }
}

void speech_stream_log_heap(const char *reason)
{
    ESP_LOGI(TAG,
             "[HEAP][%s] total_free=%lu internal_free=%lu internal_largest=%lu psram_free=%lu min_total_free=%lu",
             reason ? reason : "unknown",
             (unsigned long)esp_get_free_heap_size(),
             (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
             (unsigned long)esp_get_minimum_free_heap_size());
}

void notify_voice_wakeup_request_after_monitor(void)
{
    /*
     * 只投递事件，不直接启动任务。
     * 后续由 main/app_state 统一调度 start_voice_wakeup_task()。
     */
    speech_post_event(EVENT_RECV_VOICE_WAKEUP);
}

void mic_debug_log_frame(const char *where,
                         esp_err_t read_ret,
                         const int16_t *pcm,
                         size_t samples,
                         bool vad_valid,
                         bool is_voice)
{
#if MIC_DEBUG_ENABLE
    int32_t sum_abs = 0;
    int16_t peak = 0;

    if (read_ret != ESP_OK || pcm == NULL || samples == 0) {
        ESP_LOGW(TAG, "[MIC][%s] read_ret=%d", where ? where : "unknown", (int)read_ret);
        return;
    }

    for (size_t i = 0; i < samples; i++) {
        int16_t v = pcm[i];
        int16_t av = v >= 0 ? v : -v;
        if (av > peak) {
            peak = av;
        }
        sum_abs += av;
    }

    ESP_LOGI(TAG,
             "[MIC][%s] samples=%lu peak=%d avg_abs=%ld vad_valid=%d voice=%d first=%d,%d,%d,%d",
             where ? where : "unknown",
             (unsigned long)samples,
             peak,
             (long)(sum_abs / (int32_t)samples),
             vad_valid,
             is_voice,
             samples > 0 ? pcm[0] : 0,
             samples > 1 ? pcm[1] : 0,
             samples > 2 ? pcm[2] : 0,
             samples > 3 ? pcm[3] : 0);
#else
    (void)where;
    (void)read_ret;
    (void)pcm;
    (void)samples;
    (void)vad_valid;
    (void)is_voice;
#endif
}

static void mic_raw_monitor_task(void *pvParameters)
{
    int16_t *audio_buffer = NULL;
    uint32_t start_ms;
    esp_err_t ret;

    (void)pvParameters;

    ESP_LOGW(TAG, "麦克风原始数据检测任务启动，将检测 %d 秒", MIC_RAW_MONITOR_SECONDS);
    speech_stream_log_heap("raw_monitor_start");

    if (i2s_rx_handle == NULL) {
        ESP_LOGI(TAG, "麦克风未初始化，开始 micro_init");
        ret = micro_init();

        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "麦克风初始化失败，无法检测原始数据");
            g_mic_raw_monitor_done = true;
            g_mic_raw_monitor_task_handle = NULL;
            notify_voice_wakeup_request_after_monitor();
            vTaskDelete(NULL);
            return;
        }
    }

    audio_buffer = (int16_t *)malloc(FRAME_SAMPLES * sizeof(int16_t));
    if (audio_buffer == NULL) {
        ESP_LOGE(TAG,
                 "麦克风检测缓冲区分配失败 free_heap=%lu internal_free=%lu internal_largest=%lu",
                 (unsigned long)esp_get_free_heap_size(),
                 (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

        g_mic_raw_monitor_done = true;
        g_mic_raw_monitor_task_handle = NULL;
        notify_voice_wakeup_request_after_monitor();
        vTaskDelete(NULL);
        return;
    }

    for (int i = 0; i < 3; i++) {
        ret = micro_read(audio_buffer, FRAME_SAMPLES);
        mic_debug_log_frame("raw_monitor_warmup",
                            ret,
                            ret == ESP_OK ? audio_buffer : NULL,
                            ret == ESP_OK ? FRAME_SAMPLES : 0,
                            false,
                            false);
    }

    start_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);

    while (((uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS) - start_ms) <
           MIC_RAW_MONITOR_SECONDS * 1000U) {

        ret = micro_read(audio_buffer, FRAME_SAMPLES);

        if (ret == ESP_OK) {
            mic_debug_log_frame("raw_monitor",
                                ESP_OK,
                                audio_buffer,
                                FRAME_SAMPLES,
                                false,
                                false);
        } else {
            mic_debug_log_frame("raw_monitor", ret, NULL, 0, false, false);
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }

    free(audio_buffer);
    audio_buffer = NULL;

    ESP_LOGW(TAG, "麦克风原始数据检测任务结束，投递语音唤醒请求事件");
    speech_stream_log_heap("raw_monitor_before_delete");

    g_mic_raw_monitor_done = true;
    g_mic_raw_monitor_task_handle = NULL;

    notify_voice_wakeup_request_after_monitor();

    vTaskDelete(NULL);
}

void start_mic_raw_monitor_task(void)
{
    BaseType_t ret;

    if (g_mic_raw_monitor_task_handle != NULL) {
        ESP_LOGW(TAG, "麦克风原始数据检测任务已在运行");
        return;
    }

    speech_stream_log_heap("before_create_raw_monitor");

    ret = xTaskCreatePinnedToCore(mic_raw_monitor_task,
                                  "mic_raw_monitor",
                                  MIC_RAW_MONITOR_TASK_STACK_SIZE,
                                  NULL,
                                  6,
                                  &g_mic_raw_monitor_task_handle,
                                  0);

    if (ret != pdPASS) {
        ESP_LOGE(TAG,
                 "创建麦克风原始数据检测任务失败 ret=%ld total_free=%lu internal_free=%lu internal_largest=%lu psram_free=%lu",
                 (long)ret,
                 (unsigned long)esp_get_free_heap_size(),
                 (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));

        g_mic_raw_monitor_task_handle = NULL;
        g_mic_raw_monitor_done = true;
        notify_voice_wakeup_request_after_monitor();
        return;
    }

    ESP_LOGI(TAG, "麦克风原始数据检测任务创建成功 handle=%p", g_mic_raw_monitor_task_handle);
}
