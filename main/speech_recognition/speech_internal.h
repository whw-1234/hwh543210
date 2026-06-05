#ifndef __SPEECH_INTERNAL_H
#define __SPEECH_INTERNAL_H

#include "speech_recognition.h"

#include "esp_websocket_client.h"
#include "esp_crt_bundle.h"
#include "cJSON.h"
#include "crypto_utils.h"
#include "mem_utils.h"
#include "mbedtls/base64.h"
#include "esp_sntp.h"
#include "esp_netif.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_system.h"

#include "micro.h"
#include "speaker.h"

#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define OMNI_WS_URL "wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=qwen3-omni-flash-realtime"

/*
 * 不建议把真实 API Key 写死在代码里。
 * 推荐在 menuconfig 中配置 CONFIG_OMNI_API_KEY，或在编译参数中定义 OMNI_API_KEY。
 */
#ifndef OMNI_API_KEY
#ifdef CONFIG_OMNI_API_KEY
#define OMNI_API_KEY CONFIG_OMNI_API_KEY
#else
#define OMNI_API_KEY "PLEASE_REPLACE_WITH_YOUR_API_KEY"
#endif
#endif

#define OMNI_VOICE                   "Dylan"
#define OMNI_OUTPUT_SAMPLE_RATE      24000
#define OMNI_SERVER_VAD_THRESHOLD    0.5f
#define OMNI_SERVER_VAD_SILENCE_MS   650

#define SAMPLE_RATE                           16000
#define FRAME_SAMPLES                         640
#define MODEL_DIR                             "model"
#define FIRST_TURN_WAIT_USER_SPEAK_TIMEOUT_MS 8000
#define NEXT_TURN_WAIT_USER_SPEAK_TIMEOUT_MS  3000
#define PRE_SPEECH_CACHE_FRAMES               8
#define TIME_VALID_EPOCH                      1609459200
#define WS_CONNECT_WAIT_MS                    10000
#define RESPONSE_WAIT_MS                      25000

#define OMNI_AUDIO_DELTA_QUEUE_LEN            16
#define OMNI_START_PLAY_BUFFER_PACKETS        3

#define OMNI_PRECONNECT_ENABLE                1
#define VOICE_WAKEUP_WAIT_OMNI_PRECONNECT     1
#define OMNI_PRECONNECT_RETRY_DELAY_MS        3000
#define OMNI_KEEP_PRECONNECTED_AFTER_CONVERSATION 1

#define MIC_DEBUG_ENABLE                      0
#define MIC_RAW_MONITOR_ENABLE                0
#define MIC_RAW_MONITOR_SECONDS               15

#define VOICE_WAKEUP_TASK_STACK_SIZE          8192
#define REALTIME_SPEECH_TASK_STACK_SIZE       12288
#define OMNI_PREPARE_TASK_STACK_SIZE          10240
#define OMNI_AUDIO_DECODE_TASK_STACK_SIZE     6144
#define MIC_RAW_MONITOR_TASK_STACK_SIZE       8192

extern i2s_chan_handle_t i2s_rx_handle;
extern EventGroupHandle_t system_event_group;

extern TaskHandle_t g_realtime_speech_task_handle;
extern TaskHandle_t g_voice_wakeup_task_handle;
extern TaskHandle_t g_omni_prepare_task_handle;
extern TaskHandle_t g_omni_audio_decode_task_handle;
extern TaskHandle_t g_mic_raw_monitor_task_handle;

extern volatile bool g_mic_raw_monitor_done;
extern bool g_is_followup_turn;

/*
 * Omni 对话轮次标志。
 *
 * 按语义分三组：
 *   ws       — WebSocket 连接状态
 *   tx       — 音频发送控制（决定何时停止录音）
 *   rx       — 服务器响应状态（决定何时退出等待）
 *   result   — 本轮结果标记（决定超时后的处理方式）
 *
 * 由 WebSocket 回调写入，由 realtime 任务读取。
 * 不是状态机——多个标志可以同时为 true。
 */
typedef struct {
    /* WebSocket 连接状态 */
    volatile bool ws_connected;

    /* 音频发送控制：决定 realtime 任务何时停止发送音频 */
    volatile bool server_speech_started;
    volatile bool server_speech_stopped;
    volatile bool input_audio_committed;
    volatile bool response_started;

    /* 服务器响应状态：决定何时退出等待循环 */
    volatile bool response_done;
    volatile bool response_audio_done;

    /* 结果标记：决定超时后的处理方式 */
    volatile bool has_audio_reply;
} omni_turn_flags_t;

extern omni_turn_flags_t g_omni_flags;

extern volatile uint32_t g_audio_delta_count;
extern volatile uint32_t g_audio_delta_bytes;

extern char g_last_user_asr[512];
extern char g_last_bot_asr[512];

void speech_post_event(EventBits_t bits);
void speech_stream_log_heap(const char *reason);
void notify_voice_wakeup_request_after_monitor(void);
void mic_debug_log_frame(const char *where,
                         esp_err_t read_ret,
                         const int16_t *pcm,
                         size_t samples,
                         bool vad_valid,
                         bool is_voice);

void omni_reset_turn_state(void);
esp_err_t speech_omni_connect_new(esp_websocket_client_handle_t *out_client);
esp_err_t speech_omni_send_audio_append(esp_websocket_client_handle_t client,
                                         const int16_t *pcm,
                                         size_t sample_count);
esp_err_t speech_omni_acquire_client(esp_websocket_client_handle_t *out_client,
                                      bool *using_shared_client);
void speech_omni_release_used_client(esp_websocket_client_handle_t client,
                                     bool using_shared_client);

esp_err_t omni_audio_pipeline_ensure_started(void);
bool omni_audio_delta_post_from_callback(const char *b64);
void omni_audio_delta_queue_reset(void);
void omni_pending_audio_reset(void);

#endif
