#include "speaker.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <math.h>
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_err.h"
#include "esp_system.h"
#include "esp_log.h"

#define BUFFER_SIZE                   2048
#define SPEAKER_DESC_QUEUE_LEN        24
#define SPEAKER_ENQUEUE_TIMEOUT_MS    20

#define SPK_BCLK_GPIO       (GPIO_NUM_41)
#define SPK_LCLK_GPIO       (GPIO_NUM_2)
#define SPK_DATA_GPIO       (GPIO_NUM_42)
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
static const char *TAG = "SPEAKER";

static i2s_chan_handle_t i2s_tx_handle = NULL;
static int g_i2s_sample_rate = 0;
static bool g_i2s_inited = false;

static int16_t audio_buffer[BUFFER_SIZE / 2];
static SemaphoreHandle_t s_audio_buf_mutex = NULL;

typedef struct {
    uint8_t *data;
    size_t len;
    bool need_free;
} speaker_pcm_node_t;

static QueueHandle_t g_speaker_queue = NULL;
static TaskHandle_t g_speaker_task_handle = NULL;
static SemaphoreHandle_t g_speaker_mutex = NULL;
static volatile bool g_speaker_task_running = false;
static volatile bool g_speaker_busy = false;

static esp_err_t speaker_reconfig_if_needed(int sample_rate)
{
    if (g_i2s_inited && g_i2s_sample_rate == sample_rate) {
        return ESP_OK;
    }

    if (g_i2s_inited) {
        if (i2s_tx_handle) {
            i2s_channel_disable(i2s_tx_handle);
            i2s_del_channel(i2s_tx_handle);
            i2s_tx_handle = NULL;
        }
        g_i2s_inited = false;
        g_i2s_sample_rate = 0;
    }

    i2s_chan_config_t chan_cfg = {
        .id = SPEAKER_I2S_PORT,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = 8,
        .dma_frame_num = 512,
        .auto_clear = true,
        .intr_priority = 0,
    };

    esp_err_t ret = i2s_new_channel(&chan_cfg, &i2s_tx_handle, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "创建I2S通道失败: %s", esp_err_to_name(ret));
        return ret;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .bclk = SPK_BCLK_GPIO,
            .dout = SPK_DATA_GPIO,
            .ws   = SPK_LCLK_GPIO,
            .mclk = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv   = false,
            }
        },
    };

    ret = i2s_channel_init_std_mode(i2s_tx_handle, &std_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "初始化I2S标准模式失败: %s", esp_err_to_name(ret));
        i2s_del_channel(i2s_tx_handle);
        i2s_tx_handle = NULL;
        return ret;
    }

    ret = i2s_channel_enable(i2s_tx_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "启用I2S通道失败: %s", esp_err_to_name(ret));
        i2s_del_channel(i2s_tx_handle);
        i2s_tx_handle = NULL;
        return ret;
    }

    g_i2s_inited = true;
    g_i2s_sample_rate = sample_rate;

    ESP_LOGI(TAG, "扬声器I2S初始化完成: %d Hz", sample_rate);
    return ESP_OK;
}

static void speaker_free_node(speaker_pcm_node_t *node)
{
    if (!node) {
        return;
    }

    if (node->need_free && node->data) {
        heap_caps_free(node->data);
    }

    node->data = NULL;
    node->len = 0;
    node->need_free = false;
}

static void speaker_flush_queue(void)
{
    speaker_pcm_node_t node;

    if (!g_speaker_queue) {
        return;
    }

    while (xQueueReceive(g_speaker_queue, &node, 0) == pdTRUE) {
        speaker_free_node(&node);
    }
}

static bool speaker_enqueue_node(speaker_pcm_node_t *node, TickType_t wait_ticks)
{
    if (!node || !node->data || node->len == 0 || !g_speaker_queue) {
        return false;
    }

    if (xQueueSend(g_speaker_queue, node, wait_ticks) != pdTRUE) {
        return false;
    }

    return true;
}

static void speaker_stream_task(void *pvParameters)
{
    int sample_rate = (int)(intptr_t)pvParameters;
    speaker_pcm_node_t node;

    if (speaker_init_stream(sample_rate) != ESP_OK) {
        ESP_LOGE(TAG, "扬声器流初始化失败");
        g_speaker_task_running = false;
        g_speaker_task_handle = NULL;
        g_speaker_busy = false;
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "扬声器流任务已启动");

    while (g_speaker_task_running) {
        if (xQueueReceive(g_speaker_queue, &node, pdMS_TO_TICKS(100)) == pdTRUE) {
            if (node.data && node.len > 0) {
                g_speaker_busy = true;
                esp_err_t ret = speaker_write_stream(node.data, node.len);
                if (ret != ESP_OK) {
                    ESP_LOGE(TAG, "扬声器流写入失败: %s", esp_err_to_name(ret));
                }
                speaker_free_node(&node);

                if (uxQueueMessagesWaiting(g_speaker_queue) == 0) {
                    g_speaker_busy = false;
                }
            }
        } else {
            if (uxQueueMessagesWaiting(g_speaker_queue) == 0) {
                g_speaker_busy = false;
            }
        }
    }

    speaker_flush_queue();
    g_speaker_busy = false;
    g_speaker_task_handle = NULL;
    ESP_LOGW(TAG, "扬声器流任务已结束");
    vTaskDelete(NULL);
}

esp_err_t speaker_init_stream(int sample_rate)
{
    esp_err_t ret;

    if (!g_speaker_mutex) {
        g_speaker_mutex = xSemaphoreCreateMutex();
        if (!g_speaker_mutex) {
            ESP_LOGE(TAG, "创建扬声器互斥锁失败");
            return ESP_FAIL;
        }
    }

    if (!s_audio_buf_mutex) {
        s_audio_buf_mutex = xSemaphoreCreateRecursiveMutex();
        if (!s_audio_buf_mutex) {
            ESP_LOGE(TAG, "创建音频缓冲区互斥锁失败");
            return ESP_FAIL;
        }
    }

    if (!g_speaker_queue) {
        g_speaker_queue = xQueueCreate(SPEAKER_DESC_QUEUE_LEN, sizeof(speaker_pcm_node_t));
        if (!g_speaker_queue) {
            ESP_LOGE(TAG, "创建扬声器队列失败");
            return ESP_FAIL;
        }
    }

    if (esp_get_free_heap_size() < BUFFER_SIZE) {
        ESP_LOGE(TAG, "堆内存不足: %lu", (unsigned long)esp_get_free_heap_size());
        return ESP_ERR_NO_MEM;
    }

    if (xSemaphoreTake(g_speaker_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    ret = speaker_reconfig_if_needed(sample_rate);

    xSemaphoreGive(g_speaker_mutex);
    return ret;
}

esp_err_t speaker_start_stream_task(int sample_rate)
{
    BaseType_t task_ret;
    esp_err_t ret;

    if (g_speaker_task_running) {
        return ESP_OK;
    }

    ret = speaker_init_stream(sample_rate);
    if (ret != ESP_OK) {
        return ret;
    }

    g_speaker_task_running = true;
    g_speaker_busy = false;

    task_ret = xTaskCreatePinnedToCore(
        speaker_stream_task,
        "speaker_stream_task",
        4096,
        (void *)(intptr_t)sample_rate,
        6,
        &g_speaker_task_handle,
        0
    );

    if (task_ret != pdPASS) {
        g_speaker_task_running = false;
        ESP_LOGE(TAG, "创建扬声器流任务失败");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "扬声器流任务已启动");
    return ESP_OK;
}

esp_err_t speaker_write_stream(const uint8_t *pcm_data, size_t data_len)
{
    size_t offset = 0;
    int error_count = 0;

    if (!pcm_data || data_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!g_i2s_inited || !i2s_tx_handle) {
        return ESP_ERR_INVALID_STATE;
    }

    while (offset < data_len) {
        size_t bytes_to_play = (data_len - offset > BUFFER_SIZE) ? BUFFER_SIZE : (data_len - offset);
        size_t bytes_written = 0;

        xSemaphoreTakeRecursive(s_audio_buf_mutex, portMAX_DELAY);

        memcpy(audio_buffer, pcm_data + offset, bytes_to_play);

        esp_err_t ret = i2s_channel_write(
            i2s_tx_handle,
            audio_buffer,
            bytes_to_play,
            &bytes_written,
            portMAX_DELAY
        );

        xSemaphoreGiveRecursive(s_audio_buf_mutex);

        if (ret != ESP_OK) {
            error_count++;
            if (error_count > 10) {
                return ret;
            }
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }

        offset += bytes_written;
    }

    return ESP_OK;
}

bool speaker_stream_enqueue_take_buffer(uint8_t *pcm_data, size_t data_len)
{
    speaker_pcm_node_t node;

    if (!pcm_data || data_len == 0 || !g_speaker_queue) {
        if (pcm_data) {
            heap_caps_free(pcm_data);
        }
        return false;
    }

    node.data = pcm_data;
    node.len = data_len;
    node.need_free = true;

    if (!speaker_enqueue_node(&node, pdMS_TO_TICKS(SPEAKER_ENQUEUE_TIMEOUT_MS))) {
        heap_caps_free(pcm_data);
        return false;
    }

    return true;
}

bool speaker_stream_is_idle(void)
{
    if (!g_speaker_task_running || !g_speaker_queue) {
        return true;
    }

    if (uxQueueMessagesWaiting(g_speaker_queue) == 0 && !g_speaker_busy) {
        return true;
    }

    return false;
}

bool speaker_stream_wait_idle(uint32_t timeout_ms)
{
    uint32_t start_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);

    while (1) {
        uint32_t now_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);

        if (speaker_stream_is_idle()) {
            return true;
        }

        if ((now_ms - start_ms) >= timeout_ms) {
            return false;
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

size_t speaker_stream_get_queue_waiting(void)
{
    if (!g_speaker_queue) {
        return 0;
    }

    return (size_t)uxQueueMessagesWaiting(g_speaker_queue);
}

esp_err_t play_normal_pcm_file(const char *file_path)
{
    struct stat st;
    FILE *file;
    size_t file_size;
    const int NORMAL_SAMPLE_RATE = 16000;
    esp_err_t ret;
    size_t offset = 0;

    if (stat(file_path, &st) != 0) {
        ESP_LOGE(TAG, "PCM文件不存在: %s", file_path);
        return ESP_ERR_NOT_FOUND;
    }

    file = fopen(file_path, "rb");
    if (!file) {
        ESP_LOGE(TAG, "打开PCM文件失败: %s", file_path);
        return ESP_ERR_INVALID_ARG;
    }

    file_size = st.st_size;

    ret = speaker_init_stream(NORMAL_SAMPLE_RATE);
    if (ret != ESP_OK) {
        fclose(file);
        return ret;
    }

    g_speaker_busy = true;

    while (offset < file_size) {
        size_t bytes_to_play = (file_size - offset > BUFFER_SIZE) ? BUFFER_SIZE : (file_size - offset);
        size_t bytes_read;

        xSemaphoreTakeRecursive(s_audio_buf_mutex, portMAX_DELAY);
        bytes_read = fread(audio_buffer, 1, bytes_to_play, file);
        xSemaphoreGiveRecursive(s_audio_buf_mutex);

        if (bytes_read == 0) {
            break;
        }

        ret = speaker_write_stream((const uint8_t *)audio_buffer, bytes_read);
        if (ret != ESP_OK) {
            fclose(file);
            g_speaker_busy = false;
            return ret;
        }

        offset += bytes_read;
    }

    g_speaker_busy = false;
    fclose(file);
    ESP_LOGI(TAG, "PCM播放完成: %s", file_path);
    return ESP_OK;
}
esp_err_t speaker_play_tone(uint16_t frequency_hz, uint32_t duration_ms, uint32_t sample_rate)
{
    if (frequency_hz == 0 || duration_ms == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    // 确保 I2S 以所需采样率启动
    esp_err_t ret = speaker_init_stream(sample_rate);
    if (ret != ESP_OK) {
        return ret;
    }

    // 计算总样本数
    uint32_t total_samples = (uint32_t)((uint64_t)sample_rate * duration_ms / 1000);
    const int16_t amplitude = 20000;   // 留有裕量，避免削顶

    g_speaker_busy = true;

    uint32_t i = 0;
    while (i < total_samples) {
        // 一次最多填充 BUFFER_SIZE/2 个样本
        uint32_t chunk_samples = (total_samples - i) > (BUFFER_SIZE / 2) 
                                 ? (BUFFER_SIZE / 2) 
                                 : (total_samples - i);

        xSemaphoreTakeRecursive(s_audio_buf_mutex, portMAX_DELAY);
        for (uint32_t j = 0; j < chunk_samples; j++) {
            double t = (double)(i + j) / sample_rate;
            double value = sin(2.0 * M_PI * frequency_hz * t);
            audio_buffer[j] = (int16_t)(amplitude * value);
        }
        xSemaphoreGiveRecursive(s_audio_buf_mutex);

        size_t bytes = chunk_samples * sizeof(int16_t);
        ret = speaker_write_stream((const uint8_t *)audio_buffer, bytes);
        if (ret != ESP_OK) {
            g_speaker_busy = false;
            return ret;
        }
        i += chunk_samples;
    }

    g_speaker_busy = false;
    return ESP_OK;
}
static void audio_task(void *pvParameters)
{
    (void)pvParameters;

    ESP_LOGI(TAG, "Start music playback");

    esp_err_t ret = play_normal_pcm_file("/sdcard/gansha.pcm");
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Play music failed: %s", esp_err_to_name(ret));
    }
    
    vTaskDelete(NULL);
}

void start_audio_task(void)
{
    BaseType_t ret;

    ret = xTaskCreatePinnedToCore(
        audio_task,
        "audio_task",
        8192,
        NULL,
        5,
        NULL,
        0
    );
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "创建音频任务失败");
    }
}