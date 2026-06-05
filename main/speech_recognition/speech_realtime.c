#include "speech_internal.h"

#define TAG "SPEECH_REALTIME"

TaskHandle_t g_realtime_speech_task_handle = NULL;
bool g_is_followup_turn = false;

static bool wait_response_done_and_audio_idle(uint32_t timeout_ms)
{
    uint32_t waited = 0;

    while (waited < timeout_ms) {
        if (g_omni_flags.response_done) {
            bool idle = speaker_stream_wait_idle(8000);
            return idle;
        }

        vTaskDelay(pdMS_TO_TICKS(50));
        waited += 50;
    }

    return false;
}

void realtime_speech_recognition_task(void *pvParameters)
{
    esp_websocket_client_handle_t client = NULL;
    int16_t *audio_buffer = NULL;
    int16_t *pre_speech_cache = NULL;

    int cache_count = 0;
    int cache_pos = 0;

    uint32_t frame_ms;
    uint32_t current_wait_user_speak_timeout_ms;
    uint32_t wait_speak_ms = 0;

    bool voice_started = false;
    bool using_shared_client = false;

    esp_err_t mic_ret;

    (void)pvParameters;

    ESP_LOGI(TAG, "实时 Omni 任务已启动");

    omni_reset_turn_state();

    if (i2s_rx_handle == NULL && micro_init() != ESP_OK) {
        ESP_LOGE(TAG, "麦克风初始化失败");
        goto cleanup;
    }

    if (speaker_start_stream_task(OMNI_OUTPUT_SAMPLE_RATE) != ESP_OK ||
        speaker_init_stream(OMNI_OUTPUT_SAMPLE_RATE) != ESP_OK) {
        ESP_LOGE(TAG, "扬声器流初始化失败");
        goto cleanup;
    }

    if (omni_audio_pipeline_ensure_started() != ESP_OK) {
        ESP_LOGE(TAG, "Omni 音频管道启动失败");
        goto cleanup;
    }

    if (speech_omni_acquire_client(&client, &using_shared_client) != ESP_OK || client == NULL) {
        ESP_LOGE(TAG, "Omni 客户端获取失败");
        goto cleanup;
    }

    audio_buffer = (int16_t *)malloc(FRAME_SAMPLES * sizeof(int16_t));

    pre_speech_cache = (int16_t *)heap_caps_malloc(
        PRE_SPEECH_CACHE_FRAMES * FRAME_SAMPLES * sizeof(int16_t),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    );

    if (pre_speech_cache == NULL) {
        pre_speech_cache = (int16_t *)calloc(PRE_SPEECH_CACHE_FRAMES * FRAME_SAMPLES,
                                             sizeof(int16_t));
    }

    if (audio_buffer == NULL || pre_speech_cache == NULL) {
        ESP_LOGE(TAG, "音频缓冲区分配失败");
        goto cleanup;
    }

    micro_vad_reset();

    for (int i = 0; i < 3; i++) {
        mic_ret = micro_read(audio_buffer, FRAME_SAMPLES);

        mic_debug_log_frame("realtime_warmup",
                            mic_ret,
                            mic_ret == ESP_OK ? audio_buffer : NULL,
                            mic_ret == ESP_OK ? FRAME_SAMPLES : 0,
                            false,
                            false);

        if (mic_ret != ESP_OK) {
            break;
        }
    }

    ESP_LOGI(TAG, "实时语音识别已准备好，开始等待用户说话");

    frame_ms = (FRAME_SAMPLES * 1000U) / SAMPLE_RATE;

    current_wait_user_speak_timeout_ms =
        g_is_followup_turn ? NEXT_TURN_WAIT_USER_SPEAK_TIMEOUT_MS
                           : FIRST_TURN_WAIT_USER_SPEAK_TIMEOUT_MS;

    while (1) {
        bool is_voice;

        if (!esp_websocket_client_is_connected(client)) {
            ESP_LOGW(TAG, "Omni 客户端在录音期间断开");
            break;
        }

        mic_ret = micro_read(audio_buffer, FRAME_SAMPLES);

        if (mic_ret != ESP_OK) {
            mic_debug_log_frame("realtime", mic_ret, NULL, 0, false, false);
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        memcpy(pre_speech_cache + cache_pos * FRAME_SAMPLES,
               audio_buffer,
               FRAME_SAMPLES * sizeof(int16_t));

        cache_pos = (cache_pos + 1) % PRE_SPEECH_CACHE_FRAMES;

        if (cache_count < PRE_SPEECH_CACHE_FRAMES) {
            cache_count++;
        }

        is_voice = micro_voice(audio_buffer, FRAME_SAMPLES, 0);

        mic_debug_log_frame("realtime",
                            ESP_OK,
                            audio_buffer,
                            FRAME_SAMPLES,
                            true,
                            is_voice);

        if (!voice_started) {
            wait_speak_ms += frame_ms;

            if (is_voice) {
                int start = (cache_pos - cache_count + PRE_SPEECH_CACHE_FRAMES) %
                            PRE_SPEECH_CACHE_FRAMES;

                voice_started = true;

                ESP_LOGI(TAG, "检测到语音，开始传输");

                for (int k = 0; k < cache_count; k++) {
                    int idx = (start + k) % PRE_SPEECH_CACHE_FRAMES;

                    if (speech_omni_send_audio_append(client,
                                                      pre_speech_cache + idx * FRAME_SAMPLES,
                                                      FRAME_SAMPLES) != ESP_OK) {
                        ESP_LOGE(TAG, "发送缓存音频失败");
                        goto cleanup;
                    }
                }

                continue;
            }

            if (wait_speak_ms >= current_wait_user_speak_timeout_ms) {
                ESP_LOGW(TAG, "超时未检测到语音");

                g_is_followup_turn = false;
                speech_post_event(EVENT_CONVERSATION_TIMEOUT);

                goto cleanup;
            }

            continue;
        }

        if (speech_omni_send_audio_append(client, audio_buffer, FRAME_SAMPLES) != ESP_OK) {
            ESP_LOGE(TAG, "发送音频失败");
            goto cleanup;
        }

        if (g_omni_flags.server_speech_stopped ||
            g_omni_flags.input_audio_committed ||
            g_omni_flags.response_started) {
            break;
        }
    }

    if (wait_response_done_and_audio_idle(RESPONSE_WAIT_MS)) {
        g_is_followup_turn = true;

        if (g_omni_flags.has_audio_reply) {
            speech_post_event(EVENT_TTS_FINISHED);
        } else {
            ESP_LOGW(TAG, "未收到音频回复");
            speech_post_event(EVENT_CONVERSATION_TIMEOUT);
        }
    } else {
        ESP_LOGW(TAG, "等待 Omni 响应/音频空闲超时");

        g_is_followup_turn = false;
        speech_post_event(EVENT_CONVERSATION_TIMEOUT);
    }

cleanup:
    omni_audio_delta_queue_reset();
    omni_pending_audio_reset();

    speech_omni_release_used_client(client, using_shared_client);

    if (pre_speech_cache != NULL) {
        app_free(pre_speech_cache);
    }

    if (audio_buffer != NULL) {
        app_free(audio_buffer);
    }

    g_realtime_speech_task_handle = NULL;

    ESP_LOGI(TAG, "实时 Omni 任务完成");

    vTaskDelete(NULL);
}

void start_realtime_speech_recognition_task(void)
{
    BaseType_t ret;

    if (g_realtime_speech_task_handle != NULL) {
        ESP_LOGW(TAG, "实时语音识别任务已在运行");
        return;
    }

    ESP_LOGI(TAG, "启动实时语音识别任务");

    ret = xTaskCreatePinnedToCore(realtime_speech_recognition_task,
                                  "realtime_speech",
                                  REALTIME_SPEECH_TASK_STACK_SIZE,
                                  NULL,
                                  5,
                                  &g_realtime_speech_task_handle,
                                  0);

    if (ret != pdPASS) {
        ESP_LOGE(TAG,
                 "创建实时语音识别任务失败 ret=%ld total_free=%lu internal_free=%lu internal_largest=%lu psram_free=%lu",
                 (long)ret,
                 (unsigned long)esp_get_free_heap_size(),
                 (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));

        g_realtime_speech_task_handle = NULL;
    }
}
