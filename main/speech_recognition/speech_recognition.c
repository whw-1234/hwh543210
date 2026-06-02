#include "speech_internal.h"

#define TAG "SPEECH_RECOGNITION"

void speech_recognition_task(void *pvParameters)
{
    (void)pvParameters;

    ESP_LOGW(TAG, "离线语音识别任务已废弃，请使用 start_voice_wakeup_task/start_realtime_speech_recognition_task");

    vTaskDelete(NULL);
}

void start_speech_recognition_task(void)
{
    xTaskCreatePinnedToCore(speech_recognition_task,
                            "speech_stream",
                            8192,
                            NULL,
                            5,
                            NULL,
                            0);
}
