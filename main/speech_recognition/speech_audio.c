#include "speech_internal.h"

#define TAG "SPEECH_AUDIO"

typedef struct {
    char *b64_data;
    size_t b64_len;
} omni_audio_delta_item_t;

typedef struct {
    uint8_t *pcm_data;
    size_t pcm_len;
} omni_pcm_pending_item_t;

TaskHandle_t g_omni_audio_decode_task_handle = NULL;

static QueueHandle_t g_omni_audio_delta_queue = NULL;
static omni_pcm_pending_item_t g_pending_audio[OMNI_START_PLAY_BUFFER_PACKETS];
static size_t g_pending_audio_count = 0;
static bool g_audio_playback_started = false;

void omni_audio_delta_queue_reset(void)
{
    omni_audio_delta_item_t item;

    if (g_omni_audio_delta_queue == NULL) {
        return;
    }

    while (xQueueReceive(g_omni_audio_delta_queue, &item, 0) == pdTRUE) {
        if (item.b64_data != NULL) {
            app_free(item.b64_data);
        }
    }
}

void omni_pending_audio_reset(void)
{
    for (size_t i = 0; i < g_pending_audio_count; i++) {
        if (g_pending_audio[i].pcm_data != NULL) {
            app_free(g_pending_audio[i].pcm_data);
            g_pending_audio[i].pcm_data = NULL;
            g_pending_audio[i].pcm_len = 0;
        }
    }

    g_pending_audio_count = 0;
    g_audio_playback_started = false;
}

static bool omni_pending_audio_push(uint8_t *pcm_data, size_t pcm_len)
{
    if (pcm_data == NULL || pcm_len == 0) {
        return false;
    }

    if (g_pending_audio_count >= OMNI_START_PLAY_BUFFER_PACKETS) {
        return false;
    }

    g_pending_audio[g_pending_audio_count].pcm_data = pcm_data;
    g_pending_audio[g_pending_audio_count].pcm_len = pcm_len;
    g_pending_audio_count++;

    return true;
}

static bool omni_pending_audio_flush_to_speaker(void)
{
    bool all_ok = true;

    for (size_t i = 0; i < g_pending_audio_count; i++) {
        bool ok = speaker_stream_enqueue_take_buffer(g_pending_audio[i].pcm_data,
                                                     g_pending_audio[i].pcm_len);

        if (!ok) {
            all_ok = false;
        }

        g_pending_audio[i].pcm_data = NULL;
        g_pending_audio[i].pcm_len = 0;
    }

    g_pending_audio_count = 0;

    if (all_ok) {
        g_audio_playback_started = true;
    }

    return all_ok;
}

static esp_err_t omni_audio_pipeline_init_if_needed(void)
{
    if (g_omni_audio_delta_queue == NULL) {
        g_omni_audio_delta_queue = xQueueCreate(OMNI_AUDIO_DELTA_QUEUE_LEN,
                                                sizeof(omni_audio_delta_item_t));

        if (g_omni_audio_delta_queue == NULL) {
            ESP_LOGE(TAG, "创建 Omni 音频增量队列失败");
            return ESP_FAIL;
        }
    }

    return ESP_OK;
}

static void omni_audio_decode_task(void *pvParameters)
{
    omni_audio_delta_item_t item;

    (void)pvParameters;

    ESP_LOGI(TAG, "Omni 音频解码任务已启动");

    while (1) {
        if (xQueueReceive(g_omni_audio_delta_queue, &item, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        if (item.b64_data != NULL && item.b64_len > 0) {
            size_t need_len = 0;
            size_t out_len = 0;

            int ret = app_base64_decode(item.b64_data, item.b64_len,
                                        NULL, &need_len);

            if (ret == 0 || ret == MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL) {
                uint8_t *pcm_buf = (uint8_t *)heap_caps_malloc(
                    need_len,
                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
                );

                if (pcm_buf == NULL) {
                    pcm_buf = (uint8_t *)heap_caps_malloc(need_len, MALLOC_CAP_8BIT);
                }

                if (pcm_buf != NULL) {
                    if (app_base64_decode(item.b64_data, item.b64_len,
                                          pcm_buf, &out_len) == 0) {
                        bool ok = false;

                        g_audio_delta_count++;
                        g_audio_delta_bytes += (uint32_t)out_len;

                        if (!g_audio_playback_started) {
                            if (!omni_pending_audio_push(pcm_buf, out_len)) {
                                ok = speaker_stream_enqueue_take_buffer(pcm_buf, out_len);

                                if (ok) {
                                    g_audio_playback_started = true;
                                    g_omni_flags.has_audio_reply = true;
                                }
                            } else {
                                if (g_pending_audio_count >= OMNI_START_PLAY_BUFFER_PACKETS) {
                                    ok = omni_pending_audio_flush_to_speaker();

                                    if (ok) {
                                        g_omni_flags.has_audio_reply = true;
                                    }
                                } else {
                                    ok = true;
                                }
                            }
                        } else {
                            ok = speaker_stream_enqueue_take_buffer(pcm_buf, out_len);

                            if (ok) {
                                g_omni_flags.has_audio_reply = true;
                            }
                        }

                        if (!ok) {
                            app_free(pcm_buf);
                        }
                    } else {
                        app_free(pcm_buf);
                    }
                }
            }
        }

        if (item.b64_data != NULL) {
            app_free(item.b64_data);
        }
    }
}

esp_err_t omni_audio_pipeline_ensure_started(void)
{
    if (omni_audio_pipeline_init_if_needed() != ESP_OK) {
        return ESP_FAIL;
    }

    if (g_omni_audio_decode_task_handle != NULL) {
        return ESP_OK;
    }

    if (xTaskCreatePinnedToCore(omni_audio_decode_task,
                                "omni_audio_decode",
                                OMNI_AUDIO_DECODE_TASK_STACK_SIZE,
                                NULL,
                                5,
                                &g_omni_audio_decode_task_handle,
                                0) != pdPASS) {
        g_omni_audio_decode_task_handle = NULL;
        ESP_LOGE(TAG, "创建 Omni 音频解码任务失败");
        return ESP_FAIL;
    }

    return ESP_OK;
}

bool omni_audio_delta_post_from_callback(const char *b64)
{
    omni_audio_delta_item_t item;
    size_t len;
    char *copy;

    if (b64 == NULL || g_omni_audio_delta_queue == NULL) {
        return false;
    }

    len = strlen(b64);

    copy = (char *)heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (copy == NULL) {
        copy = (char *)heap_caps_malloc(len + 1, MALLOC_CAP_8BIT);
    }

    if (copy == NULL) {
        return false;
    }

    memcpy(copy, b64, len + 1);

    item.b64_data = copy;
    item.b64_len = len;

    if (xQueueSend(g_omni_audio_delta_queue, &item, 10) != pdTRUE) {
        app_free(copy);
        return false;
    }

    return true;
}
