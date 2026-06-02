#include "micro.h"
#include "sd.h"

#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>
#include <errno.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_err.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

static const char *TAG = "MICRO";

/* ==================== VAD 配置参数 ==================== */
#define VAD_VOICE_ENERGY_RATIO     2
#define VAD_VOICE_START_DELAY_MS   120
#define VAD_VOICE_END_DELAY_MS     220
#define VAD_ZCR_LOW                3
#define VAD_ZCR_HIGH               300
#define VAD_PEAK_FACTOR_MIN        15
#define VAD_STABLE_ENERGY_RATIO    0.2f

/* ==================== 麦克风配置 ==================== */

/*
 * 正常运行时关闭。
 * 如果后面还要排查麦克风数据，再改成 1。
 */
#define MICRO_RAW_DEBUG_ENABLE        0
#define MICRO_RAW_DEBUG_INTERVAL_MS   500

/*
 * 你现在日志已经证明 LEFT 有数据：
 * raw_nz=512/512
 * pcm_nz=510/512
 */
#define MICRO_I2S_SLOT_MASK           I2S_STD_SLOT_LEFT

/*
 * 保持 14。
 * 你日志里已经出现过 pcm_abs_max=32666，
 * 说明不能再放大，否则容易削波。
 */
#define MICRO_RAW_TO_PCM_SHIFT        14

#define MICRO_DEBUG_DUMP_FIRST_COUNT  4

/*
 * 后台采集任务每次从 I2S 读多少个 32bit raw sample。
 * 512 samples @ 16kHz 约 32ms。
 */
#define MICRO_CAPTURE_CHUNK_SAMPLES   512

/*
 * 后台采集任务配置。
 */
#define MICRO_CAPTURE_TASK_STACK_SIZE 4096
#define MICRO_CAPTURE_TASK_PRIORITY   7
#define MICRO_CAPTURE_TASK_CORE       0

/*
 * micro_read() 等待环形缓冲数据的单次等待时间。
 */
#define MICRO_READ_WAIT_SLICE_MS      20

/*
 * 环形缓冲满时丢弃最旧数据，保证后续读取到的是较新的语音。
 */
#define MICRO_RINGBUF_DROP_OLDEST     1

/*
 * 麦克风事件队列长度。
 * app_state 不及时取事件时，队列满会丢弃最旧事件。
 */
#define MICRO_EVENT_QUEUE_SIZE        8

static MICRO_STATE s_micro_state = MICRO_UNINITIALIZED;

const char *micro_state_name(MICRO_STATE state)
{
    switch (state) {
        case MICRO_UNINITIALIZED: return "UNINITIALIZED";
        case MICRO_READY:         return "READY";
        case MICRO_ERROR:         return "ERROR";
        default:                  return "UNKNOWN";
    }
}

static void micro_update_state(MICRO_STATE new_state)
{
    if (s_micro_state == new_state) {
        return;
    }

    s_micro_state = new_state;
    ESP_LOGI(TAG, "micro state -> %s", micro_state_name(new_state));
}

MICRO_STATE micro_get_state(void)
{
    return s_micro_state;
}

i2s_chan_handle_t i2s_rx_handle = NULL;

vad_tracker_t g_vad_tracker = {
    .state = VAD_STATE_SILENCE,
    .voice_accum_ms = 0,
    .silence_accum_ms = 0,
    .noise_floor = 10000,
    .prev_energy = 0,
    .initialized = false
};

vad_config_t g_vad_config = {
    .voice_energy_ratio = VAD_VOICE_ENERGY_RATIO,
    .voice_start_delay_ms = VAD_VOICE_START_DELAY_MS,
    .voice_end_delay_ms = VAD_VOICE_END_DELAY_MS,
    .zcr_low = VAD_ZCR_LOW,
    .zcr_high = VAD_ZCR_HIGH,
    .peak_factor_min = VAD_PEAK_FACTOR_MIN,
    .stable_energy_ratio = VAD_STABLE_ENERGY_RATIO
};

typedef struct {
    void *ptr;
    bool from_psram;
} tracked_ptr_t;

typedef struct {
    int16_t *data;
    size_t capacity;
    size_t read_pos;
    size_t write_pos;
    size_t used;
} micro_pcm_ringbuf_t;

/*
 * s_micro_mutex:
 * 保护 I2S 初始化、采集任务启动等全局生命周期。
 *
 * s_ring_mutex:
 * 保护 PCM 环形缓冲区读写指针。
 *
 * s_ring_data_sem:
 * 统计环形缓冲区里可读 sample 数量。
 * micro_read() 用它阻塞等待数据。
 */
static SemaphoreHandle_t s_micro_mutex = NULL;
static SemaphoreHandle_t s_ring_mutex = NULL;
static SemaphoreHandle_t s_ring_data_sem = NULL;

/*
 * app_state 风格事件队列。
 *
 * micro.c 不直接推进业务状态，只把事件缓存起来，
 * 再设置 EVENT_MICRO_EVENT_READY 通知 app_state 来取。
 */
static SemaphoreHandle_t s_event_mutex = NULL;
static micro_event_t s_event_queue[MICRO_EVENT_QUEUE_SIZE];
static size_t s_event_read_pos = 0;
static size_t s_event_write_pos = 0;
static size_t s_event_used = 0;

static micro_pcm_ringbuf_t s_pcm_rb = {0};
static tracked_ptr_t s_pcm_ring_storage = {NULL, false};

static TaskHandle_t s_micro_capture_task_handle = NULL;
static volatile bool s_micro_capture_stop = false;
static volatile bool s_micro_capture_running = false;
static volatile uint32_t s_ring_overrun_count = 0;

static esp_err_t micro_mutex_init_if_needed(void)
{
    if (s_micro_mutex == NULL) {
        s_micro_mutex = xSemaphoreCreateMutex();
        if (s_micro_mutex == NULL) {
            ESP_LOGE(TAG, "create mic mutex failed");
            return ESP_FAIL;
        }
    }

    return ESP_OK;
}

static esp_err_t micro_event_queue_init_if_needed(void)
{
    if (s_event_mutex == NULL) {
        s_event_mutex = xSemaphoreCreateMutex();
        if (s_event_mutex == NULL) {
            ESP_LOGE(TAG, "create event mutex failed");
            return ESP_FAIL;
        }
    }

    return ESP_OK;
}

static void micro_emit_event(micro_event_type_t type,
                             const char *filename,
                             int duration_sec,
                             esp_err_t result)
{
    micro_event_t event;

    if (micro_event_queue_init_if_needed() != ESP_OK) {
        return;
    }

    memset(&event, 0, sizeof(event));
    event.type = type;
    event.duration_sec = duration_sec;
    event.result = result;

    if (filename != NULL) {
        snprintf(event.filename, sizeof(event.filename), "%s", filename);
    }

    if (xSemaphoreTake(s_event_mutex, pdMS_TO_TICKS(20)) != pdTRUE) {
        ESP_LOGW(TAG, "emit event lock timeout, type=%d", (int)type);
        return;
    }

    if (s_event_used >= MICRO_EVENT_QUEUE_SIZE) {
        /*
         * 队列满时丢弃最旧事件，保证 app_state 取到的是最新状态。
         */
        s_event_read_pos = (s_event_read_pos + 1) % MICRO_EVENT_QUEUE_SIZE;
        s_event_used--;
        ESP_LOGW(TAG, "micro event queue full, drop oldest");
    }

    s_event_queue[s_event_write_pos] = event;
    s_event_write_pos = (s_event_write_pos + 1) % MICRO_EVENT_QUEUE_SIZE;
    s_event_used++;

    xSemaphoreGive(s_event_mutex);

    if (system_event_group != NULL) {
        xEventGroupSetBits(system_event_group, EVENT_MICRO_EVENT_READY);
    }
}

bool micro_fetch_event(micro_event_t *out_event)
{
    bool has_event = false;

    if (out_event == NULL) {
        return false;
    }

    if (micro_event_queue_init_if_needed() != ESP_OK) {
        return false;
    }

    memset(out_event, 0, sizeof(*out_event));
    out_event->type = MICRO_EVENT_NONE;

    if (xSemaphoreTake(s_event_mutex, pdMS_TO_TICKS(20)) != pdTRUE) {
        return false;
    }

    if (s_event_used > 0) {
        *out_event = s_event_queue[s_event_read_pos];
        s_event_read_pos = (s_event_read_pos + 1) % MICRO_EVENT_QUEUE_SIZE;
        s_event_used--;
        has_event = true;
    }

    xSemaphoreGive(s_event_mutex);
    return has_event;
}

static void safe_free(tracked_ptr_t *ptr)
{
    if (!ptr || !ptr->ptr) {
        return;
    }

    if (ptr->from_psram) {
        heap_caps_free(ptr->ptr);
    } else {
        free(ptr->ptr);
    }

    ptr->ptr = NULL;
    ptr->from_psram = false;
}

static tracked_ptr_t tracked_malloc(size_t size, bool prefer_psram)
{
    tracked_ptr_t result = {NULL, false};

    if (prefer_psram) {
        result.ptr = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (result.ptr) {
            result.from_psram = true;
            return result;
        }
    }

    result.ptr = malloc(size);
    result.from_psram = false;
    return result;
}

static void micro_ringbuf_reset(micro_pcm_ringbuf_t *rb, int16_t *storage, size_t capacity)
{
    rb->data = storage;
    rb->capacity = capacity;
    rb->read_pos = 0;
    rb->write_pos = 0;
    rb->used = 0;
}

static esp_err_t micro_ring_pipeline_init_if_needed(void)
{
    if (s_ring_mutex == NULL) {
        s_ring_mutex = xSemaphoreCreateMutex();
        if (s_ring_mutex == NULL) {
            ESP_LOGE(TAG, "create ring mutex failed");
            return ESP_FAIL;
        }
    }

    if (s_ring_data_sem == NULL) {
        s_ring_data_sem = xSemaphoreCreateCounting(MIC_RINGBUF_SIZE_SAMPLES, 0);
        if (s_ring_data_sem == NULL) {
            ESP_LOGE(TAG, "create ring data semaphore failed");
            return ESP_FAIL;
        }
    }

    if (s_pcm_ring_storage.ptr == NULL) {
        s_pcm_ring_storage = tracked_malloc(MIC_RINGBUF_SIZE_SAMPLES * sizeof(int16_t), true);
        if (s_pcm_ring_storage.ptr == NULL) {
            ESP_LOGE(TAG,
                     "alloc pcm ring buffer failed, samples=%u bytes=%u total_free=%lu internal_free=%lu psram_free=%lu",
                     (unsigned int)MIC_RINGBUF_SIZE_SAMPLES,
                     (unsigned int)(MIC_RINGBUF_SIZE_SAMPLES * sizeof(int16_t)),
                     (unsigned long)esp_get_free_heap_size(),
                     (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                     (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            return ESP_ERR_NO_MEM;
        }

        micro_ringbuf_reset(&s_pcm_rb,
                            (int16_t *)s_pcm_ring_storage.ptr,
                            MIC_RINGBUF_SIZE_SAMPLES);

        ESP_LOGI(TAG,
                 "PCM ring buffer allocated, samples=%u bytes=%u mem=%s",
                 (unsigned int)MIC_RINGBUF_SIZE_SAMPLES,
                 (unsigned int)(MIC_RINGBUF_SIZE_SAMPLES * sizeof(int16_t)),
                 s_pcm_ring_storage.from_psram ? "PSRAM" : "heap");
    }

    return ESP_OK;
}

static void micro_ring_clear_locked(void)
{
    s_pcm_rb.read_pos = 0;
    s_pcm_rb.write_pos = 0;
    s_pcm_rb.used = 0;
    s_ring_overrun_count = 0;

    if (s_ring_data_sem != NULL) {
        while (xSemaphoreTake(s_ring_data_sem, 0) == pdTRUE) {
            /* drain semaphore count */
        }
    }
}

static bool micro_ring_write_sample_from_capture(int16_t sample)
{
    bool should_give_sem = false;

    if (s_ring_mutex == NULL || s_ring_data_sem == NULL || s_pcm_rb.data == NULL) {
        return false;
    }

    if (xSemaphoreTake(s_ring_mutex, pdMS_TO_TICKS(5)) != pdTRUE) {
        return false;
    }

    if (s_pcm_rb.used >= s_pcm_rb.capacity) {
#if MICRO_RINGBUF_DROP_OLDEST
        s_pcm_rb.read_pos = (s_pcm_rb.read_pos + 1) % s_pcm_rb.capacity;
        s_pcm_rb.used--;
        s_ring_overrun_count++;

        /*
         * 满缓冲时 semaphore count 理论上已经是 capacity。
         * 丢一个旧样本再写一个新样本，可读数量不变，不再 give。
         */
        should_give_sem = false;
#else
        xSemaphoreGive(s_ring_mutex);
        return false;
#endif
    } else {
        should_give_sem = true;
    }

    s_pcm_rb.data[s_pcm_rb.write_pos] = sample;
    s_pcm_rb.write_pos = (s_pcm_rb.write_pos + 1) % s_pcm_rb.capacity;
    s_pcm_rb.used++;

    xSemaphoreGive(s_ring_mutex);

    if (should_give_sem) {
        xSemaphoreGive(s_ring_data_sem);
    }

    return true;
}

static bool micro_ring_read_one_sample(int16_t *out)
{
    if (out == NULL || s_ring_mutex == NULL || s_pcm_rb.data == NULL) {
        return false;
    }

    if (xSemaphoreTake(s_ring_mutex, pdMS_TO_TICKS(20)) != pdTRUE) {
        return false;
    }

    if (s_pcm_rb.used == 0) {
        xSemaphoreGive(s_ring_mutex);
        return false;
    }

    *out = s_pcm_rb.data[s_pcm_rb.read_pos];
    s_pcm_rb.read_pos = (s_pcm_rb.read_pos + 1) % s_pcm_rb.capacity;
    s_pcm_rb.used--;

    xSemaphoreGive(s_ring_mutex);
    return true;
}

static void micro_log_raw_debug(const int32_t *raw_buf,
                                const int16_t *pcm_buf,
                                size_t n,
                                size_t bytes_read)
{
#if MICRO_RAW_DEBUG_ENABLE
    static uint32_t last_debug_ms = 0;
    uint32_t now_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);

    int32_t raw_min = INT32_MAX;
    int32_t raw_max = INT32_MIN;
    int32_t raw_abs_max = 0;
    uint32_t raw_nonzero = 0;
    uint64_t raw_energy = 0;

    int16_t pcm_min = INT16_MAX;
    int16_t pcm_max = INT16_MIN;
    int32_t pcm_abs_max = 0;
    uint32_t pcm_nonzero = 0;
    uint64_t pcm_energy = 0;

    int32_t first_raw[MICRO_DEBUG_DUMP_FIRST_COUNT] = {0};
    int16_t first_pcm[MICRO_DEBUG_DUMP_FIRST_COUNT] = {0};

    size_t i;

    if (now_ms - last_debug_ms < MICRO_RAW_DEBUG_INTERVAL_MS) {
        return;
    }

    last_debug_ms = now_ms;

    for (i = 0; i < n; i++) {
        int32_t raw = raw_buf[i];
        int16_t pcm = pcm_buf[i];
        int32_t abs_raw = raw;
        int32_t abs_pcm = pcm;

        if (i < MICRO_DEBUG_DUMP_FIRST_COUNT) {
            first_raw[i] = raw;
            first_pcm[i] = pcm;
        }

        if (raw < raw_min) raw_min = raw;
        if (raw > raw_max) raw_max = raw;
        if (raw != 0) raw_nonzero++;

        if (abs_raw < 0) {
            abs_raw = (abs_raw == INT32_MIN) ? INT32_MAX : -abs_raw;
        }

        if (abs_raw > raw_abs_max) {
            raw_abs_max = abs_raw;
        }

        raw_energy += (uint64_t)((int64_t)raw * (int64_t)raw);

        if (pcm < pcm_min) pcm_min = pcm;
        if (pcm > pcm_max) pcm_max = pcm;
        if (pcm != 0) pcm_nonzero++;

        if (abs_pcm < 0) {
            abs_pcm = -abs_pcm;
        }

        if (abs_pcm > pcm_abs_max) {
            pcm_abs_max = abs_pcm;
        }

        pcm_energy += (uint64_t)((int32_t)pcm * (int32_t)pcm);
    }

    if (n > 0) {
        raw_energy /= n;
        pcm_energy /= n;
    } else {
        raw_min = 0;
        raw_max = 0;
        pcm_min = 0;
        pcm_max = 0;
    }

    ESP_LOGI(TAG,
             "[RAW_MIC] bytes=%u n=%u slot=%s shift=%d raw_nz=%lu/%u raw_min=%ld raw_max=%ld raw_abs_max=%ld raw_E=%llu first=[%ld,%ld,%ld,%ld] overrun=%lu",
             (unsigned int)bytes_read,
             (unsigned int)n,
             MICRO_I2S_SLOT_MASK == I2S_STD_SLOT_LEFT ? "LEFT" : "RIGHT",
             MICRO_RAW_TO_PCM_SHIFT,
             (unsigned long)raw_nonzero,
             (unsigned int)n,
             (long)raw_min,
             (long)raw_max,
             (long)raw_abs_max,
             (unsigned long long)raw_energy,
             (long)first_raw[0],
             (long)first_raw[1],
             (long)first_raw[2],
             (long)first_raw[3],
             (unsigned long)s_ring_overrun_count);

    ESP_LOGI(TAG,
             "[PCM_MIC] pcm_nz=%lu/%u pcm_min=%d pcm_max=%d pcm_abs_max=%ld pcm_E=%llu first=[%d,%d,%d,%d]",
             (unsigned long)pcm_nonzero,
             (unsigned int)n,
             (int)pcm_min,
             (int)pcm_max,
             (long)pcm_abs_max,
             (unsigned long long)pcm_energy,
             (int)first_pcm[0],
             (int)first_pcm[1],
             (int)first_pcm[2],
             (int)first_pcm[3]);
#else
    (void)raw_buf;
    (void)pcm_buf;
    (void)n;
    (void)bytes_read;
#endif
}

static void micro_capture_task(void *pvParameters)
{
    int32_t *raw_buf = NULL;
    int16_t *pcm_debug_buf = NULL;

    (void)pvParameters;

    raw_buf = (int32_t *)heap_caps_malloc(
        MICRO_CAPTURE_CHUNK_SAMPLES * sizeof(int32_t),
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT
    );

#if MICRO_RAW_DEBUG_ENABLE
    pcm_debug_buf = (int16_t *)heap_caps_malloc(
        MICRO_CAPTURE_CHUNK_SAMPLES * sizeof(int16_t),
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT
    );
#endif

    if (raw_buf == NULL) {
        ESP_LOGE(TAG,
                 "alloc capture raw buffer failed, samples=%u internal_free=%lu",
                 (unsigned int)MICRO_CAPTURE_CHUNK_SAMPLES,
                 (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

        s_micro_capture_running = false;
        s_micro_capture_task_handle = NULL;
        vTaskDelete(NULL);
        return;
    }

    s_micro_capture_running = true;
    ESP_LOGI(TAG, "micro capture task started");

    while (!s_micro_capture_stop) {
        size_t bytes_read = 0;
        esp_err_t ret;
        size_t n;
        size_t i;
        i2s_chan_handle_t handle = i2s_rx_handle;

        if (handle == NULL) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        memset(raw_buf, 0, MICRO_CAPTURE_CHUNK_SAMPLES * sizeof(int32_t));

        ret = i2s_channel_read(
            handle,
            raw_buf,
            MICRO_CAPTURE_CHUNK_SAMPLES * sizeof(int32_t),
            &bytes_read,
            pdMS_TO_TICKS(TimeOut_ms)
        );

        if (ret != ESP_OK) {
            ESP_LOGE(TAG,
                     "i2s_channel_read in capture task failed: %s, bytes_read=%u",
                     esp_err_to_name(ret),
                     (unsigned int)bytes_read);
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        n = bytes_read / sizeof(int32_t);

        for (i = 0; i < n; i++) {
            int16_t sample = (int16_t)(raw_buf[i] >> MICRO_RAW_TO_PCM_SHIFT);
            (void)micro_ring_write_sample_from_capture(sample);

#if MICRO_RAW_DEBUG_ENABLE
            if (pcm_debug_buf != NULL) {
                pcm_debug_buf[i] = sample;
            }
#endif
        }

#if MICRO_RAW_DEBUG_ENABLE
        if (pcm_debug_buf != NULL) {
            micro_log_raw_debug(raw_buf, pcm_debug_buf, n, bytes_read);
        }
#endif
    }

    ESP_LOGI(TAG, "micro capture task stopped");

    if (raw_buf) {
        heap_caps_free(raw_buf);
        raw_buf = NULL;
    }

#if MICRO_RAW_DEBUG_ENABLE
    if (pcm_debug_buf) {
        heap_caps_free(pcm_debug_buf);
        pcm_debug_buf = NULL;
    }
#endif

    s_micro_capture_running = false;
    s_micro_capture_task_handle = NULL;
    vTaskDelete(NULL);
}

static esp_err_t micro_start_capture_task_locked(void)
{
    BaseType_t task_ret;

    if (s_micro_capture_task_handle != NULL) {
        return ESP_OK;
    }

    s_micro_capture_stop = false;

    task_ret = xTaskCreatePinnedToCore(
        micro_capture_task,
        "micro_capture",
        MICRO_CAPTURE_TASK_STACK_SIZE,
        NULL,
        MICRO_CAPTURE_TASK_PRIORITY,
        &s_micro_capture_task_handle,
        MICRO_CAPTURE_TASK_CORE
    );

    if (task_ret != pdPASS) {
        s_micro_capture_task_handle = NULL;
        ESP_LOGE(TAG,
                 "create micro_capture task failed total_free=%lu internal_free=%lu internal_largest=%lu psram_free=%lu",
                 (unsigned long)esp_get_free_heap_size(),
                 (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        return ESP_FAIL;
    }

    return ESP_OK;
}

/*
 * 必须在 s_micro_mutex 已经加锁后调用。
 */
static esp_err_t micro_init_locked(void)
{
    esp_err_t ret;

    ret = micro_event_queue_init_if_needed();
    if (ret != ESP_OK) {
        return ret;
    }

    ret = micro_ring_pipeline_init_if_needed();
    if (ret != ESP_OK) {
        return ret;
    }

    if (i2s_rx_handle != NULL && s_micro_capture_task_handle != NULL) {
        return ESP_OK;
    }

    if (i2s_rx_handle) {
        i2s_channel_disable(i2s_rx_handle);
        i2s_del_channel(i2s_rx_handle);
        i2s_rx_handle = NULL;
    }

    i2s_chan_config_t chan_cfg =
        I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);

    ret = i2s_new_channel(&chan_cfg, NULL, &i2s_rx_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(ret));
        return ret;
    }

    i2s_std_config_t cfg = {
        .clk_cfg = {
            .sample_rate_hz = sound_rate,
            .clk_src = I2S_CLK_SRC_PLL_160M,
            .mclk_multiple = I2S_MCLK_MULTIPLE_256,
        },
        .slot_cfg = {
            .data_bit_width = I2S_DATA_BIT_WIDTH_32BIT,
            .slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT,
            .slot_mode = I2S_SLOT_MODE_MONO,
            .slot_mask = MICRO_I2S_SLOT_MASK,
            .ws_width = 32,
            .ws_pol = false,
            .bit_shift = true,
            .left_align = true,
            .big_endian = false,
            .bit_order_lsb = false,
        },
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .ws = MIC_WS,
            .din = MIC_DIN,
            .bclk = MIC_SCK,
        },
    };

    ret = i2s_channel_init_std_mode(i2s_rx_handle, &cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_init_std_mode failed: %s", esp_err_to_name(ret));
        i2s_del_channel(i2s_rx_handle);
        i2s_rx_handle = NULL;
        return ret;
    }

    ret = i2s_channel_enable(i2s_rx_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_enable failed: %s", esp_err_to_name(ret));
        i2s_del_channel(i2s_rx_handle);
        i2s_rx_handle = NULL;
        return ret;
    }

    if (xSemaphoreTake(s_ring_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
        micro_ring_clear_locked();
        xSemaphoreGive(s_ring_mutex);
    }

    ret = micro_start_capture_task_locked();
    if (ret != ESP_OK) {
        i2s_channel_disable(i2s_rx_handle);
        i2s_del_channel(i2s_rx_handle);
        i2s_rx_handle = NULL;
        return ret;
    }

    ESP_LOGI(TAG,
             "I2S microphone initialized with PCM ring buffer, port=I2S_NUM_0, slot=%s, rate=%d, shift=%d, BCLK=%d, WS=%d, DIN=%d",
             MICRO_I2S_SLOT_MASK == I2S_STD_SLOT_LEFT ? "LEFT" : "RIGHT",
             sound_rate,
             MICRO_RAW_TO_PCM_SHIFT,
             MIC_SCK,
             MIC_WS,
             MIC_DIN);

    return ESP_OK;
}

esp_err_t micro_init(void)
{
    esp_err_t ret;

    ret = micro_mutex_init_if_needed();
    if (ret != ESP_OK) {
        micro_update_state(MICRO_ERROR);
        return ret;
    }

    if (xSemaphoreTake(s_micro_mutex, pdMS_TO_TICKS(1000)) != pdTRUE) {
        ESP_LOGE(TAG, "micro_init lock timeout");
        micro_update_state(MICRO_ERROR);
        return ESP_ERR_TIMEOUT;
    }

    ret = micro_init_locked();

    xSemaphoreGive(s_micro_mutex);

    if (ret == ESP_OK) {
        micro_update_state(MICRO_READY);
    } else {
        micro_update_state(MICRO_ERROR);
    }

    return ret;
}

esp_err_t micro_read(int16_t *buffer, size_t sample_count)
{
    esp_err_t ret;
    size_t i;
    uint32_t start_ms;
    uint32_t timeout_ms;

    if (!buffer || sample_count == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    ret = micro_mutex_init_if_needed();
    if (ret != ESP_OK) {
        return ret;
    }

    if (xSemaphoreTake(s_micro_mutex, pdMS_TO_TICKS(1000)) != pdTRUE) {
        ESP_LOGE(TAG, "micro_read init lock timeout");
        return ESP_ERR_TIMEOUT;
    }

    if (s_micro_state != MICRO_READY) {
        ret = micro_init_locked();
        if (ret != ESP_OK) {
            micro_update_state(MICRO_ERROR);
            xSemaphoreGive(s_micro_mutex);
            return ret;
        }
        micro_update_state(MICRO_READY);
    }

    xSemaphoreGive(s_micro_mutex);

    start_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
    timeout_ms = (TimeOut_ms > 0) ? (uint32_t)TimeOut_ms : 1000U;

    for (i = 0; i < sample_count; i++) {
        uint32_t now_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
        uint32_t elapsed_ms = now_ms - start_ms;
        TickType_t wait_ticks;

        if (elapsed_ms >= timeout_ms) {
            memset(buffer + i, 0, (sample_count - i) * sizeof(int16_t));

            ESP_LOGW(TAG,
                     "micro_read timeout, got=%u need=%u overrun=%lu",
                     (unsigned int)i,
                     (unsigned int)sample_count,
                     (unsigned long)s_ring_overrun_count);

            return ESP_ERR_TIMEOUT;
        }

        wait_ticks = pdMS_TO_TICKS(MICRO_READ_WAIT_SLICE_MS);

        if (xSemaphoreTake(s_ring_data_sem, wait_ticks) != pdTRUE) {
            continue;
        }

        if (!micro_ring_read_one_sample(&buffer[i])) {
            buffer[i] = 0;
        }
    }

    return ESP_OK;
}

static uint64_t calculate_energy(const int16_t *samples, size_t count)
{
    int64_t e = 0;
    size_t i;

    for (i = 0; i < count; i++) {
        int32_t s = samples[i];
        e += (int64_t)s * s;
    }

    return (count > 0) ? (uint64_t)(e / (int64_t)count) : 0;
}

static uint32_t calculate_zcr(const int16_t *samples, size_t count)
{
    uint32_t zcr = 0;
    size_t i;

    for (i = 1; i < count; i++) {
        if ((samples[i - 1] >= 0 && samples[i] < 0) ||
            (samples[i - 1] < 0 && samples[i] >= 0)) {
            zcr++;
        }
    }

    return zcr;
}

static uint16_t calculate_peak_factor_x10(const int16_t *samples, size_t count)
{
    int64_t sum_abs = 0;
    int32_t max_abs = 0;
    size_t i;

    for (i = 0; i < count; i++) {
        int32_t a = samples[i];

        if (a < 0) {
            a = -a;
        }

        sum_abs += a;

        if (a > max_abs) {
            max_abs = a;
        }
    }

    if (count == 0) {
        return 10;
    }

    uint32_t avg_abs = (uint32_t)(sum_abs / count);

    if (avg_abs == 0) {
        return 10;
    }

    return (uint16_t)(((uint64_t)max_abs * 10) / avg_abs);
}

static void update_noise_floor(uint64_t current_energy, bool allow_update)
{
    uint64_t old_nf;
    uint64_t nf;
    uint64_t min_allowed;

    if (!allow_update) {
        return;
    }

    old_nf = g_vad_tracker.noise_floor;
    nf = old_nf;

    if (current_energy == 0) {
        return;
    }

    if (current_energy < old_nf / 50) {
        return;
    }

    if (current_energy > nf) {
        nf = (nf * 7 + current_energy) / 8;
    } else {
        nf = (nf * 31 + current_energy) / 32;
    }

    min_allowed = old_nf * 97 / 100;
    if (nf < min_allowed) {
        nf = min_allowed;
    }

    if (nf < 1000) {
        nf = 1000;
    }

    g_vad_tracker.noise_floor = nf;
}

bool micro_voice(const int16_t *samples, size_t count, uint64_t threshold)
{
    uint32_t frame_duration_ms;
    uint64_t current_energy;
    uint32_t zcr;
    uint16_t peak_factor_x10;
    bool energy_ok;
    bool zcr_ok;
    bool peak_ok;
    bool stable_noise = false;
    bool is_voice;
    bool likely_silence;

    (void)threshold;

    if (samples == NULL || count == 0 || sound_rate == 0) {
        return false;
    }

    frame_duration_ms = (uint32_t)((uint64_t)count * 1000 / sound_rate);
    if (frame_duration_ms == 0) {
        frame_duration_ms = 1;
    }

    current_energy = calculate_energy(samples, count);
    zcr = calculate_zcr(samples, count);
    peak_factor_x10 = calculate_peak_factor_x10(samples, count);

    if (!g_vad_tracker.initialized) {
        g_vad_tracker.noise_floor = (current_energy > 1000) ? current_energy : 1000;
        g_vad_tracker.prev_energy = current_energy;
        g_vad_tracker.initialized = true;

        ESP_LOGI(TAG,
                 "[VAD] init noise_floor=%llu energy=%llu zcr=%lu pf_x10=%u",
                 (unsigned long long)g_vad_tracker.noise_floor,
                 (unsigned long long)current_energy,
                 (unsigned long)zcr,
                 (unsigned int)peak_factor_x10);
    }

    energy_ok = (current_energy > g_vad_tracker.noise_floor * g_vad_config.voice_energy_ratio);
    zcr_ok = (zcr >= g_vad_config.zcr_low && zcr <= g_vad_config.zcr_high);
    peak_ok = (peak_factor_x10 >= g_vad_config.peak_factor_min);

    is_voice = energy_ok && zcr_ok && peak_ok && !stable_noise;
    likely_silence = !energy_ok;

    g_vad_tracker.prev_energy = current_energy;

    switch (g_vad_tracker.state) {
        case VAD_STATE_SILENCE:
            if (is_voice) {
                g_vad_tracker.voice_accum_ms += frame_duration_ms;
                g_vad_tracker.silence_accum_ms = 0;

                if (g_vad_tracker.voice_accum_ms >= g_vad_config.voice_start_delay_ms) {
                    g_vad_tracker.state = VAD_STATE_VOICE_START;

                    /*
                     * app_state 风格：
                     * VAD 只投递“语音开始”事件，不直接启动录音/识别/上传。
                     */
                    micro_emit_event(MICRO_EVENT_VOICE_START, NULL, 0, ESP_OK);
                    return true;
                }
            } else {
                g_vad_tracker.voice_accum_ms = 0;

                if (likely_silence) {
                    update_noise_floor(current_energy, true);
                }
            }
            break;

        case VAD_STATE_VOICE_START:
            g_vad_tracker.state = VAD_STATE_VOICE;
            return true;

        case VAD_STATE_VOICE:
            if (!is_voice) {
                g_vad_tracker.silence_accum_ms += frame_duration_ms;

                if (g_vad_tracker.silence_accum_ms >= g_vad_config.voice_end_delay_ms) {
                    g_vad_tracker.state = VAD_STATE_VOICE_END;

                    /*
                     * app_state 风格：
                     * VAD 只投递“语音结束”事件。
                     */
                    micro_emit_event(MICRO_EVENT_VOICE_END, NULL, 0, ESP_OK);
                    return false;
                }
            } else {
                g_vad_tracker.silence_accum_ms = 0;
            }
            return true;

        case VAD_STATE_VOICE_END:
            g_vad_tracker.state = VAD_STATE_SILENCE;
            g_vad_tracker.voice_accum_ms = 0;
            g_vad_tracker.silence_accum_ms = 0;
            return false;

        default:
            break;
    }

    return false;
}

void micro_vad_reset(void)
{
    g_vad_tracker.state = VAD_STATE_SILENCE;
    g_vad_tracker.voice_accum_ms = 0;
    g_vad_tracker.silence_accum_ms = 0;
}

static esp_err_t micro_write_wav_header(FILE *fp, size_t total_pcm_bytes)
{
    uint32_t file_size = (uint32_t)(total_pcm_bytes + 36);
    uint32_t fmt_size = 16;
    uint16_t format_tag = 0x0001;
    uint16_t channels = 1;
    uint32_t sample_rate_val = (uint32_t)sound_rate;
    uint32_t byte_rate = (uint32_t)(sound_rate * channels * sizeof(int16_t));
    uint16_t block_align = (uint16_t)(channels * sizeof(int16_t));
    uint16_t bits_per_sample = 16;
    uint32_t data_size = (uint32_t)total_pcm_bytes;

    if (fp == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /*
     * ESP32 是小端，直接写入即可生成标准 PCM WAV 头。
     */
    if (fwrite("RIFF", 1, 4, fp) != 4) return ESP_FAIL;
    if (fwrite(&file_size, 1, 4, fp) != 4) return ESP_FAIL;
    if (fwrite("WAVE", 1, 4, fp) != 4) return ESP_FAIL;
    if (fwrite("fmt ", 1, 4, fp) != 4) return ESP_FAIL;
    if (fwrite(&fmt_size, 1, 4, fp) != 4) return ESP_FAIL;
    if (fwrite(&format_tag, 1, 2, fp) != 2) return ESP_FAIL;
    if (fwrite(&channels, 1, 2, fp) != 2) return ESP_FAIL;
    if (fwrite(&sample_rate_val, 1, 4, fp) != 4) return ESP_FAIL;
    if (fwrite(&byte_rate, 1, 4, fp) != 4) return ESP_FAIL;
    if (fwrite(&block_align, 1, 2, fp) != 2) return ESP_FAIL;
    if (fwrite(&bits_per_sample, 1, 2, fp) != 2) return ESP_FAIL;
    if (fwrite("data", 1, 4, fp) != 4) return ESP_FAIL;
    if (fwrite(&data_size, 1, 4, fp) != 4) return ESP_FAIL;

    return ESP_OK;
}

static esp_err_t record_and_save_wav_to_sdcard_impl(const char *filename,
                                                    int record_time_sec,
                                                    char *out_path,
                                                    size_t out_path_len)
{
    esp_err_t ret = ESP_OK;
    bool success = false;
    size_t total_samples;
    size_t total_bytes;
    size_t samples_left;
    size_t samples_written = 0;
    int16_t *audio_buffer = NULL;
    FILE *fp = NULL;
    char path[PATH_MAX];
    struct stat st;

    if (filename == NULL || filename[0] == '\0') {
        ESP_LOGE(TAG, "Invalid filename");
        return ESP_ERR_INVALID_ARG;
    }

    if (record_time_sec <= 0) {
        ESP_LOGE(TAG, "Invalid record_time_sec: %d", record_time_sec);
        return ESP_ERR_INVALID_ARG;
    }

    if (sound_rate <= 0) {
        ESP_LOGE(TAG, "Invalid sound_rate: %d", sound_rate);
        return ESP_ERR_INVALID_STATE;
    }

    total_samples = (size_t)record_time_sec * (size_t)sound_rate;
    total_bytes = total_samples * sizeof(int16_t);
    samples_left = total_samples;

    if (total_bytes > UINT32_MAX - 36) {
        ESP_LOGE(TAG, "WAV is too large: bytes=%u", (unsigned int)total_bytes);
        return ESP_ERR_INVALID_SIZE;
    }

    ret = micro_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "micro_init failed: 0x%x", ret);
        return ret;
    }

    if (stat("/sdcard", &st) != 0 || !S_ISDIR(st.st_mode)) {
        ESP_LOGW(TAG, "SD not ready, retry init");

        esp_err_t sd_ret = init_sd_card();
        if (sd_ret != ESP_OK) {
            ESP_LOGE(TAG, "SD init failed: 0x%x", sd_ret);
            return sd_ret;
        }
    }

    if (filename[0] == '/') {
        snprintf(path, sizeof(path), "%s", filename);
    } else {
        snprintf(path, sizeof(path), "/sdcard/%s", filename);
    }

    if (out_path != NULL && out_path_len > 0) {
        snprintf(out_path, out_path_len, "%s", path);
    }

    fp = fopen(path, "wb");
    if (fp == NULL) {
        ESP_LOGE(TAG, "open wav failed: %s errno=%d", path, errno);
        return ESP_FAIL;
    }

    ret = micro_write_wav_header(fp, total_bytes);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "write wav header failed");
        goto cleanup;
    }

    audio_buffer = (int16_t *)heap_caps_malloc(
        AUDIO_BUFFER_SIZE * sizeof(int16_t),
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT
    );

    if (audio_buffer == NULL) {
        audio_buffer = (int16_t *)malloc(AUDIO_BUFFER_SIZE * sizeof(int16_t));
    }

    if (audio_buffer == NULL) {
        ESP_LOGE(TAG, "alloc wav write buffer failed");
        ret = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    ESP_LOGI(TAG,
             "Start recording via micro_read ring buffer %d sec, rate=%d, total_samples=%u",
             record_time_sec,
             sound_rate,
             (unsigned int)total_samples);

    while (samples_left > 0) {
        size_t read_now = samples_left;
        size_t written;
        size_t j;

        if (read_now > AUDIO_BUFFER_SIZE) {
            read_now = AUDIO_BUFFER_SIZE;
        }

        ret = micro_read(audio_buffer, read_now);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "micro_read failed while recording: 0x%x", ret);
            goto cleanup;
        }

        for (j = 0; j < read_now; j++) {
            if (abs((int)audio_buffer[j]) < 50) {
                audio_buffer[j] = 0;
            }
        }

        written = fwrite(audio_buffer, sizeof(int16_t), read_now, fp);
        if (written != read_now) {
            ESP_LOGE(TAG,
                     "write wav data failed, written=%u/%u errno=%d",
                     (unsigned int)written,
                     (unsigned int)read_now,
                     errno);
            ret = ESP_FAIL;
            goto cleanup;
        }

        samples_left -= read_now;
        samples_written += read_now;
    }

    if (fflush(fp) != 0) {
        ESP_LOGE(TAG, "fflush failed errno=%d", errno);
        ret = ESP_FAIL;
        goto cleanup;
    }

    success = true;
    ret = ESP_OK;

    ESP_LOGI(TAG,
             "Saved to %s, samples=%u bytes=%u",
             path,
             (unsigned int)samples_written,
             (unsigned int)(samples_written * sizeof(int16_t) + 44));

cleanup:
    if (fp != NULL) {
        fclose(fp);
        fp = NULL;
    }

    if (audio_buffer != NULL) {
        heap_caps_free(audio_buffer);
        audio_buffer = NULL;
    }

    if (!success) {
        ESP_LOGW(TAG, "Recording failed");
    }

    return ret;
}

void record_and_save_wav_to_sdcard(const char *filename, int record_time_sec)
{
    /*
     * 兼容旧接口：
     * 旧代码如果还直接调用这个函数，依然可以完成录音保存。
     *
     * 新 app_state 流程建议调用 micro_request_record()，
     * 因为 micro_request_record() 会创建任务并通过 micro_event_t 上报完成/失败。
     */
    (void)record_and_save_wav_to_sdcard_impl(filename, record_time_sec, NULL, 0);
}

esp_err_t micro_request_record(const char *filename, int record_time_sec)
{
    recording_params_t *params = NULL;
    char *filename_copy = NULL;
    BaseType_t task_ret;

    if (filename == NULL || filename[0] == '\0' || record_time_sec <= 0) {
        return ESP_ERR_INVALID_ARG;
    }

    params = (recording_params_t *)calloc(1, sizeof(recording_params_t));
    if (params == NULL) {
        return ESP_ERR_NO_MEM;
    }

    filename_copy = strdup(filename);
    if (filename_copy == NULL) {
        free(params);
        return ESP_ERR_NO_MEM;
    }

    params->filename = filename_copy;
    params->recording_time_sec = record_time_sec;

    micro_emit_event(MICRO_EVENT_RECORD_START,
                     filename,
                     record_time_sec,
                     ESP_OK);

    task_ret = xTaskCreate(
        recording_task,
        "recording_task",
        10240,
        params,
        5,
        NULL
    );

    if (task_ret != pdPASS) {
        micro_emit_event(MICRO_EVENT_RECORD_FAILED,
                         filename,
                         record_time_sec,
                         ESP_FAIL);

        free(filename_copy);
        free(params);

        ESP_LOGE(TAG, "create recording_task failed");
        return ESP_FAIL;
    }

    return ESP_OK;
}

void recording_task(void *pvParameters)
{
    recording_params_t *params = (recording_params_t *)pvParameters;
    esp_err_t ret;
    char saved_path[PATH_MAX] = {0};

    if (params == NULL || params->filename == NULL) {
        ESP_LOGE(TAG, "recording_task invalid params");

        if (params) {
            free(params);
        }

        micro_emit_event(MICRO_EVENT_RECORD_FAILED,
                         NULL,
                         0,
                         ESP_ERR_INVALID_ARG);

        vTaskDelete(NULL);
        return;
    }

    ret = record_and_save_wav_to_sdcard_impl(params->filename,
                                             params->recording_time_sec,
                                             saved_path,
                                             sizeof(saved_path));

    if (ret == ESP_OK) {
        /*
         * app_state 风格：
         * 录音任务只上报完成事件。
         * 后续 ASR / MQTT / AI 流程由 app_state 决定。
         */
        micro_emit_event(MICRO_EVENT_RECORD_DONE,
                         saved_path[0] ? saved_path : params->filename,
                         params->recording_time_sec,
                         ESP_OK);

        ESP_LOGI(TAG, "Recording finished");
    } else {
        micro_emit_event(MICRO_EVENT_RECORD_FAILED,
                         params->filename,
                         params->recording_time_sec,
                         ret);

        ESP_LOGE(TAG, "Recording failed: %s", esp_err_to_name(ret));
    }

    free((void *)params->filename);
    free(params);

    vTaskDelete(NULL);
}