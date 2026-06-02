#ifndef MICRO_H
#define MICRO_H

#include "driver/i2s_std.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#include "esp_err.h"

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/*
 * 麦克风模块事件位。
 *
 * app_state 可以等待 EVENT_MICRO_EVENT_READY，
 * 然后调用 micro_fetch_event() 取出具体事件。
 *
 * 如果你的工程里已经统一定义了事件位，可以在别处先定义
 * EVENT_MICRO_EVENT_READY，这里不会重复定义。
 */
#ifndef EVENT_MICRO_EVENT_READY
#define EVENT_MICRO_EVENT_READY    BIT20
#endif

/*
 * 麦克风模块内部状态机（3 状态）。
 */
typedef enum {
    MICRO_UNINITIALIZED = 0,
    MICRO_READY,
    MICRO_ERROR
} MICRO_STATE;

// ==================== VAD 状态枚举 ====================
typedef enum {
    VAD_STATE_SILENCE,
    VAD_STATE_VOICE_START,
    VAD_STATE_VOICE,
    VAD_STATE_VOICE_END
} vad_sta_t;

// ==================== VAD 配置结构 ====================
typedef struct {
    uint32_t voice_energy_ratio;
    uint32_t voice_start_delay_ms;
    uint32_t voice_end_delay_ms;
    uint16_t zcr_low;
    uint16_t zcr_high;
    uint16_t peak_factor_min;
    float stable_energy_ratio;
} vad_config_t;

// ==================== VAD 运行时状态 ====================
typedef struct {
    vad_sta_t state;
    uint32_t voice_accum_ms;
    uint32_t silence_accum_ms;
    uint64_t noise_floor;
    uint64_t prev_energy;
    bool initialized;
} vad_tracker_t;

// ==================== 麦克风事件类型 ====================
typedef enum {
    MICRO_EVENT_NONE = 0,

    /*
     * VAD 检测到语音开始。
     * micro_voice() 内部产生。
     */
    MICRO_EVENT_VOICE_START,

    /*
     * VAD 检测到语音结束。
     * micro_voice() 内部产生。
     */
    MICRO_EVENT_VOICE_END,

    /*
     * app_state 请求开始录音。
     * micro_request_record() 产生。
     */
    MICRO_EVENT_RECORD_START,

    /*
     * 录音完成。
     * recording_task() 产生。
     */
    MICRO_EVENT_RECORD_DONE,

    /*
     * 录音失败。
     * recording_task() 产生。
     */
    MICRO_EVENT_RECORD_FAILED
} micro_event_type_t;

// ==================== 麦克风事件数据 ====================
typedef struct {
    micro_event_type_t type;
    char filename[128];
    int duration_sec;
    esp_err_t result;
} micro_event_t;

// ==================== 全局 VAD 变量 ====================
extern vad_tracker_t g_vad_tracker;
extern vad_config_t g_vad_config;

// ==================== 音频事件组（外部声明） ====================
extern EventGroupHandle_t system_event_group;

// 噪声更新相关常量
#define NOISE_FLOOR_MIN              3000
#define ENERGY_VALID_MIN             800
#define MIC_RINGBUF_SIZE_SAMPLES     64000   // 4秒 @ 16kHz

// ==================== 录音参数 ====================
typedef struct {
    const char *filename;
    int recording_time_sec;
} recording_params_t;

// ==================== 对外接口 ====================

/*
 * 初始化麦克风。
 * 只做 I2S / 环形缓冲 / 后台采集任务初始化。
 * 不推进业务状态。
 */
esp_err_t micro_init(void);

/*
 * 从 PCM 环形缓冲区读取 sample_count 个 16bit PCM 采样。
 */
esp_err_t micro_read(int16_t *buffer, size_t sample_count);

/*
 * VAD 判断。
 *
 * 注意：
 * 该函数只判断语音状态，并在语音开始/结束时投递 micro_event_t。
 * 业务侧不要在这里直接启动 ASR / MQTT / AI 流程。
 */
bool micro_voice(const int16_t *samples, size_t count, uint64_t threshold);

/*
 * 重置 VAD 运行状态。
 */
void micro_vad_reset(void);

/*
 * 从麦克风模块取一个事件。
 *
 * app_state 推荐用法：
 * 1. 等待 EVENT_MICRO_EVENT_READY
 * 2. 调用 micro_fetch_event(&event)
 * 3. 根据 event.type 切换 app 状态
 */
bool micro_fetch_event(micro_event_t *out_event);

/*
 * 请求开始录音。
 *
 * 这个函数只创建 recording_task，不直接进入后续业务流程。
 * 录音完成/失败后，会通过 micro_event_t 通知 app_state。
 */
esp_err_t micro_request_record(const char *filename, int record_time_sec);

/*
 * 录音并保存 WAV。
 *
 * 保留该接口是为了兼容旧代码。
 * 新的 app_state 流程推荐调用 micro_request_record()。
 */
void record_and_save_wav_to_sdcard(const char *filename, int record_time_sec);

/*
 * 录音任务。
 *
 * 任务完成后只投递 MICRO_EVENT_RECORD_DONE 或 MICRO_EVENT_RECORD_FAILED。
 */
void recording_task(void *pvParameters);

/* 获取当前模块内部状态 */
MICRO_STATE micro_get_state(void);

/* 状态名，用于日志 */
const char *micro_state_name(MICRO_STATE state);

#endif // MICRO_H