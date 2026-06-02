# 全状态机追踪 — 从启动到对话结束

本文档追踪系统中**所有状态机**的每一步变化。
每个步骤标注：触发原因 → 状态变化 → 连锁反应。

---

## 状态机全景

项目中共有 **7 个状态机**，全部采用统一模式：`XXX_STATE 枚举 + xxx_update_state()`。

```
┌─────────────────────────────────────────────────────────────────┐
│  模块         内部状态机              通知方式                   │
├─────────────────────────────────────────────────────────────────┤
│  WiFi         WIFI_STATE (4态)       → app_state_dispatch()     │
│  TCP          TCP_STATE (4态)        → 回调 → event_group       │
│  MQTT         MQTT_STATE (4态)       → app_state_dispatch()     │
│  micro        MICRO_STATE (3态)      → 仅日志                   │
│  VAD          vad_sta_t (4态)        → micro_voice() 返回值     │
│  Omni         8 个 volatile 标志     → 不是状态机，是事件标记    │
│  app_state    5 维业务状态           ← 接收所有模块通知          │
│  音频管道     3 个 bool 标志         → 控制播放策略              │
└─────────────────────────────────────────────────────────────────┘
```

### 通知路径

```
WiFi 内部 ──wifi_update_state()──→ app_state.wifi
TCP 内部  ──回调──→ event_group ──→ main.c ──→ app_state.tcp
MQTT 内部 ──mqtt_update_state()──→ app_state.mqtt
micro     ──micro_update_state()──→ (仅日志，不通知 app_state)
VAD       ──micro_voice()返回值──→ speech_realtime.c 决策
Omni      ──volatile 标志──→ speech_realtime.c 读取

app_state.conversation ← 以上所有模块的汇总
```

**核心设计：** 每个模块内部状态机管理自己的生命周期（初始化、连接、断开），
app_state 只关心业务语义（WiFi 有没有 IP、MQTT 连没连、能不能对话）。

---

## 完整时序追踪

### T+0ms：app_main()

```c
// main.c:538
void app_main(void)
{
    async_log_init();
    system_event_group = xEventGroupCreate();
    LCD_Init();
    xTaskCreate("ui_task", core=1);      // LVGL UI
    xTaskCreate("worker", core=0);       // 核心状态机
}
```

**所有状态机初始状态：**
```
① WiFi:     state=DISCONNECTED, started=false, retry_count=0
② TCP:      state=DISCONNECTED, socket_fd=-1
③ MQTT:     state=IDLE, client=NULL
④ micro:    state=UNINITIALIZED
⑤ VAD:      state=SILENCE, initialized=false
⑥ app:      wifi=DISCONNECTED, tcp=DISCONNECTED, mqtt=DISCONNECTED,
             omni=NOT_READY, conversation=IDLE, preinit_done=false
⑦ 音频管道: 未启动
```

---

### T+1ms：Worker 启动 → app_state 初始化

```c
// main.c:495
app_state_init();
app_state_dispatch(APP_EVT_START);
```

**⑥ app_state 变化：**
```
APP_EVT_START:
  error: false
  wifi: DISCONNECTED → CONNECTING    // "系统启动了，WiFi 即将连接"
```

**为什么：** START 事件告诉 app_state "系统正在启动"，WiFi 预设为 CONNECTING。

---

### T+2ms：WiFi 驱动初始化

```c
// main.c:498
wifi_manager_init();
```

**① WiFi 内部变化：**
```
started: false → true       // esp_wifi_start() 成功
state: DISCONNECTED          // 初始设置，值不变，不触发 dispatch
```

**⑥ app_state 不变。** `wifi_update_state(DISCONNECTED)` 因为值相同而不触发 dispatch。

---

### T+3ms：WiFi 发起连接

```c
// main.c:499
wifi_manager_connect("yuan", "12345678");
```

内部调用 `esp_wifi_connect()` 成功后：

**① WiFi 内部变化：**
```
state: DISCONNECTED → CONNECTING
```

**① → ⑥ 映射（wifi_update_state）：**
```c
// wifi.c:74
case WIFI_STATE_CONNECTING:
    app_state_dispatch(APP_EVT_WIFI_CONNECTING);
```

**⑥ app_state 变化：**
```
wifi: CONNECTING → CONNECTING     // 值相同，无实际变化（START 事件已设为 CONNECTING）
```

---

### T+200ms~2s：WiFi 连接过程中的重试

ESP-IDF 驱动在后台做 802.11 认证。期间可能收到 `WIFI_EVENT_STA_DISCONNECTED`：

```c
// wifi.c:107
case WIFI_EVENT_STA_DISCONNECTED:
    s_wifi.ip[0] = '\0';
    wifi_update_state(WIFI_STATE_DISCONNECTED);  // ← 回退

    if (s_wifi.retry_count < MAX_CONNECT_RETRY) {  // MAX=6
        esp_wifi_connect();
        s_wifi.retry_count++;
        wifi_update_state(WIFI_STATE_CONNECTING);   // ← 重试
    }
```

**① WiFi 内部变化（每次重试）：**
```
state: CONNECTING → DISCONNECTED → CONNECTING
retry_count: 0 → 1 → 2 → ...
```

**① → ⑥ 映射：**
```
DISCONNECTED → app_state_dispatch(APP_EVT_WIFI_DISCONNECTED)
  → ⑥ app_state: wifi=DISCONNECTED, tcp=DISCONNECTED(不变), mqtt=DISCONNECTED(不变)

CONNECTING → app_state_dispatch(APP_EVT_WIFI_CONNECTING)
  → ⑥ app_state: wifi=CONNECTING
```

**为什么 TCP/MQTT 不变：** 它们本来就是 DISCONNECTED，级联回退没有实际变化。

---

### T+2s：WiFi L2 连接成功

```c
// wifi.c:97
case WIFI_EVENT_STA_CONNECTED:
    wifi_update_state(WIFI_STATE_CONNECTED);
```

**① WiFi 内部变化：**
```
state: CONNECTING → CONNECTED
```

**① → ⑥ 映射：**
```c
// wifi.c:78
case WIFI_STATE_CONNECTED:
default:
    break;  // ← 不通知 app_state！
```

**⑥ app_state 不变。**

**为什么：** `CONNECTED` 是 L2 层面（802.11 关联成功），但还没有 IP 地址。
TCP/MQTT 还不能工作。app_state 不需要知道这个中间态。

---

### T+2.1s：获得 IP 地址

```c
// wifi.c:143
if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
    s_wifi.retry_count = 0;
    wifi_update_state(WIFI_STATE_GOT_IP);
}
```

**① WiFi 内部变化：**
```
state: CONNECTED → GOT_IP
retry_count: N → 0
ip: "" → "192.168.x.x"
```

**① → ⑥ 映射：**
```c
case WIFI_STATE_GOT_IP:
    app_state_dispatch(APP_EVT_WIFI_CONNECTED);
```

**⑥ app_state 变化：**
```
wifi: CONNECTING → GOT_IP
error: → false
```

**连锁反应：** `handle_system_state_logic()` 中 `start_network_services_once()` 的条件满足：
```c
if (!app_wifi_is_ready()) return;  // 之前 return，现在不 return 了
```

---

### T+2.2s：网络服务初始化

```c
// main.c:184
app_state_dispatch(APP_EVT_TCP_CONNECTING);
tcp_client_init(tcp_state_handler, tcp_data_handler);
tcp_server_ip_load_from_nvs();
try_connect_to_server();
mqtt_connect_once();
```

**⑥ app_state 变化（APP_EVT_TCP_CONNECTING）：**
```
tcp: DISCONNECTED → CONNECTING
```

**③ MQTT 变化（mqtt_connect_once → mqtt_client_connect）：**
```c
// mqtt.c:551
void mqtt_client_connect(void)
{
    if (!app_state_is_wifi_ready()) return;      // WiFi 未就绪则跳过
    if (s_mqtt.client == NULL) mqtt_client_init(); // 自动初始化
    if (s_mqtt.state != MQTT_STATE_IDLE) return;   // 非 IDLE 则跳过

    mqtt_update_state(MQTT_STATE_CONNECTING);      // ← 状态变更
    esp_mqtt_client_start(s_mqtt.client);
}
```

**③ MQTT 内部变化：**
```
state: IDLE → CONNECTING
```

**③ → ⑥ 映射（mqtt_update_state）：**
```c
case MQTT_STATE_CONNECTING:
    app_state_dispatch(APP_EVT_MQTT_CONNECTING);
```

**⑥ app_state 变化：**
```
mqtt: DISCONNECTED → CONNECTING
```

---

### T+2.5s：TCP 连接成功

`connect()` 返回成功，TCP 内部调用 `tcp_update_state(TCP_STATE_CONNECTED)`：

```c
// tcp.c:84
static void tcp_update_state(TCP_STATE new_state) {
    tcp_client.state = new_state;
    if (cb) cb(new_state);  // cb = tcp_state_handler
}
```

```c
// tcp.c:543
void tcp_state_handler(TCP_STATE state) {
    case TCP_STATE_CONNECTED:
        xEventGroupSetBits(system_event_group, EVENT_TCP_CONNECTED);
}
```

**② TCP 内部变化：**
```
state: CONNECTING → CONNECTED
socket_fd: -1 → (有效 fd)
session_id: N → N+1
```

**② → ⑥ 映射（通过 event_group → main.c → dispatch）：**
```c
// main.c:276
if (bits & EVENT_TCP_CONNECTED) {
    app_state_dispatch(APP_EVT_TCP_CONNECTED);
}
```

**⑥ app_state 变化：**
```
tcp: CONNECTING → CONNECTED
```

**连锁反应：** `tcp_rx_task` 被唤醒（通过 `tcp_client.event_group` 的 `TCP_CONNECTED_BIT`），
开始持续接收服务器数据。

---

### T+3s：MQTT 连接成功

ESP-MQTT 收到 CONNACK，触发 `MQTT_EVENT_CONNECTED` 回调：

```c
// mqtt.c:355
case MQTT_EVENT_CONNECTED:
    mqtt_update_state(MQTT_STATE_CONNECTED);
    // 自动订阅控制主题、属性主题...
```

**③ MQTT 内部变化：**
```
state: CONNECTING → CONNECTED
```

**③ → ⑥ 映射（mqtt_update_state）：**
```c
case MQTT_STATE_CONNECTED:
    app_state_dispatch(APP_EVT_MQTT_CONNECTED);
```

**⑥ app_state 变化：**
```
mqtt: CONNECTING → CONNECTED
```

---

### T+3.1s：Omni 预连接触发

`handle_system_state_logic()` 检测到所有前置条件满足：

```c
// main.c:437
if (state.preinit_done &&                                              // ✅
    (state.mqtt == MQTT_CONNECTED || mqtt_client_get_state() == MQTT_STATE_CONNECTED) &&  // ✅
    state.omni == OMNI_NOT_READY &&                                    // ✅
    !g_omni_preconnect_started) {                                      // ✅
    start_omni_preconnect();
}
```

**⑥ app_state 变化（APP_EVT_OMNI_PRECONNECTING）：**
```
omni: NOT_READY → PRECONNECTING
```

---

### T+3.2s~8s：Omni WebSocket 建立

`omni_prepare_task` 在后台执行 SNTP 同步 + TLS 握手 + WebSocket 连接。

**④ Omni 内部变化：**
```
g_ws_connected: false → true           // WebSocket 连接建立
g_omni_preconnected: false → true      // session.update 发送完成
```

---

### T+8s：Omni 预连接完成

```c
// main.c:447
if (state.omni == OMNI_PRECONNECTING) {
    if (speech_omni_is_preconnected()) {
        app_state_dispatch(APP_EVT_OMNI_PRECONNECTED);
        if (app_conversation_is(CONV_WAKEUP_LISTENING)) {
            start_voice_wakeup_task();
        }
    }
}
```

**⑥ app_state 变化：**
```
omni: PRECONNECTING → PRECONNECTED
conversation: IDLE → WAKEUP_LISTENING     // 自动进入唤醒监听
```

**此时全系统状态：**
```
① WiFi:  state=GOT_IP, started=true
② TCP:   state=CONNECTED
③ MQTT:  state=CONNECTED
④ micro: state=UNINITIALIZED（唤醒任务启动时才初始化）
⑤ VAD:   state=SILENCE
⑥ app:   wifi=GOT_IP, tcp=CONNECTED, mqtt=CONNECTED,
          omni=PRECONNECTED, conversation=WAKEUP_LISTENING
```

---

### T+8.1s：唤醒任务启动

```c
// speech_wakeup.c:63
voice_wakeup_task() {
    micro_init();                   // 初始化麦克风
    esp_srmodel_init(MODEL_DIR);    // 加载 WakeNet 模型
    afe_config_init(...);           // 初始化 AFE（音频前端）
}
```

**④ micro 变化（micro_init 内部）：**
```c
// micro.c:810
esp_err_t micro_init(void)
{
    ret = micro_init_locked();      // I2S 初始化 + 环形缓冲 + 采集任务
    if (ret == ESP_OK) {
        micro_update_state(MICRO_READY);
    } else {
        micro_update_state(MICRO_ERROR);
    }
}
```

**④ micro 内部变化：**
```
state: UNINITIALIZED → READY
```

**唤醒任务进入主循环：**
```c
while (!wake_detected) {
    micro_read(mic_buffer, feed_chunksize);     // 从环形缓冲读取音频
    afe_handle->feed(afe_data, feed_buff);      // 送入 AFE
    res = afe_handle->fetch(afe_data);          // 获取检测结果
    if (res->wakeup_state == WAKENET_DETECTED) {
        speech_post_event(EVENT_VOICE_WAKEUP_DETECTED);
        break;
    }
}
vTaskDelete(NULL);  // 任务自删除
```

**⑥ app_state 不变。** 唤醒监听期间无状态变化。

---

### T+15s：用户说出唤醒词

WakeNet 检测到唤醒词：

```c
// speech_wakeup.c:205
speech_post_event(EVENT_VOICE_WAKEUP_DETECTED);
// → xEventGroupSetBits(system_event_group, EVENT_VOICE_WAKEUP_DETECTED)
```

Worker 收到事件：
```c
// main.c:315
if (bits & EVENT_VOICE_WAKEUP_DETECTED) {
    app_state_dispatch(APP_EVT_WAKEUP_DETECTED);
    if (app_conversation_is(CONV_PLAYING_PROMPT)) {
        start_wakeup_prompt_task();
    }
}
```

**⑥ app_state 变化：**
```
conversation: WAKEUP_LISTENING → PLAYING_PROMPT
```

**连锁反应：** `start_wakeup_prompt_task()` 被调用。

---

### T+15.1s：播放唤醒提示音

```c
// main.c:217
wakeup_prompt_task() {
    play_normal_pcm_file("/sdcard/gansha.pcm");
    vTaskDelay(pdMS_TO_TICKS(80));

    app_state_dispatch(APP_EVT_PROMPT_FINISHED);
    xEventGroupSetBits(system_event_group, EVENT_RECV_REALTIME_SPEECH);
    vTaskDelete(NULL);
}
```

**⑥ app_state 变化（APP_EVT_PROMPT_FINISHED）：**
```
conversation: PLAYING_PROMPT → RECORDING
```

Worker 收到 `EVENT_RECV_REALTIME_SPEECH`：
```c
// main.c:327
app_state_dispatch(APP_EVT_REALTIME_SPEECH_START);
start_realtime_speech_recognition_task();
```

**⑥ app_state 变化：**
```
conversation: RECORDING → RECORDING     // 值相同，无实际变化
```

---

### T+15.2s：实时语音任务启动

```c
// speech_realtime.c:25
realtime_speech_recognition_task() {
    omni_reset_turn_state();                    // 重置所有 Omni 标志
    speech_omni_acquire_client(&client);        // 获取 WebSocket 客户端
    speaker_start_stream_task(24000);           // 扬声器流
    omni_audio_pipeline_ensure_started();       // 音频解码管道
    micro_vad_reset();                          // 重置 VAD
}
```

**④ Omni 内部变化（omni_reset_turn_state）：**
```
g_response_done: false
g_response_started: false
g_server_speech_started: false
g_server_speech_stopped: false
g_input_audio_committed: false
g_has_audio_reply: false
g_audio_delta_count: 0
g_audio_delta_bytes: 0
```

**⑤ VAD 变化（micro_vad_reset）：**
```
state: (任意) → SILENCE
voice_accum_ms: 0
silence_accum_ms: 0
```

**⑦ 音频管道变化：**
```
g_audio_playback_started: false
g_pending_audio_count: 0
```

---

### T+15.3s~T+18s：等待用户说话 + VAD 检测

每 40ms 处理一帧音频：

```c
// speech_realtime.c:112
while (1) {
    micro_read(audio_buffer, FRAME_SAMPLES);         // 读取 640 采样
    memcpy(pre_speech_cache + ..., audio_buffer, ...); // 写入预语音缓存
    is_voice = micro_voice(audio_buffer, FRAME_SAMPLES, 0);  // VAD 判断
}
```

**⑤ VAD 内部状态机运行：**

```c
// micro.c:1018
switch (g_vad_tracker.state) {
    case VAD_STATE_SILENCE:
        if (is_voice) {
            g_vad_tracker.voice_accum_ms += frame_duration_ms;  // +40ms
            if (voice_accum_ms >= 120) {                        // 120ms 阈值
                state = VAD_STATE_VOICE_START;                  // ← 确认语音开始
                micro_emit_event(MICRO_EVENT_VOICE_START);
                return true;
            }
        } else {
            voice_accum_ms = 0;                                 // 重置
            update_noise_floor(current_energy, true);           // 更新噪声底限
        }
        break;

    case VAD_STATE_VOICE_START:
        state = VAD_STATE_VOICE;     // ← 下一帧进入语音中
        return true;

    case VAD_STATE_VOICE:
        if (!is_voice) {
            silence_accum_ms += frame_duration_ms;
            if (silence_accum_ms >= 220) {                      // 220ms 阈值
                state = VAD_STATE_VOICE_END;                    // ← 确认语音结束
                return false;
            }
        } else {
            silence_accum_ms = 0;
        }
        return true;

    case VAD_STATE_VOICE_END:
        state = VAD_STATE_SILENCE;   // ← 回到静音
        return false;
}
```

**⑤ VAD 状态变化时序：**
```
帧 1~N（静音）：     SILENCE, voice_accum_ms=0
帧 N+1（用户说话）：  SILENCE, voice_accum_ms=40
帧 N+2：             SILENCE, voice_accum_ms=80
帧 N+3：             SILENCE, voice_accum_ms=120 → 确认！
                     → VOICE_START → VOICE（连续两帧）
                     micro_voice() 返回 true
```

**为什么要等 120ms：** 避免瞬时噪声（拍手、碰桌）误触发。连续 120ms 的语音能量+过零率+峰值因子三维度都达标才确认。

---

### T+18s：检测到语音，开始发送

```c
// speech_realtime.c:150
if (is_voice) {
    voice_started = true;
    // 先发送预语音缓存的前 8 帧（320ms），补全语音开头
    for (k = 0; k < cache_count; k++) {
        speech_omni_send_audio_append(client, 缓存帧, FRAME_SAMPLES);
    }
}
```

之后每帧直接发送：
```c
speech_omni_send_audio_append(client, audio_buffer, FRAME_SAMPLES);
// 内部：PCM → Base64 → JSON → WebSocket
```

**⑥ app_state 不变。** conversation 保持 RECORDING。

**④ Omni 内部变化（服务器开始处理后，按顺序）：**
```
g_server_speech_started: false → true     // 服务器检测到用户说话
g_server_speech_stopped: false → true     // 服务器检测到用户停止说话
g_input_audio_committed: false → true     // 服务器确认音频已提交
g_response_started: false → true          // 服务器开始生成响应
```

---

### T+18.5s：停止发送，等待响应

```c
// speech_realtime.c:189
if (g_server_speech_stopped || g_input_audio_committed || g_response_started) {
    break;  // 服务器已开始响应，停止发送
}
```

进入等待：
```c
// speech_realtime.c:196
wait_response_done_and_audio_idle(RESPONSE_WAIT_MS);
// 同时等待：g_response_done == true && speaker_stream_is_idle() == true
```

---

### T+18.6s~T+22s：TTS 音频流式到达

Omni 服务器通过 WebSocket 发送多次 `response.audio.delta`：

```c
// speech_omni.c:382
if (type == "response.audio.delta") {
    omni_audio_delta_post_from_callback(delta->valuestring);
}
```

**⑦ 音频管道运行：**

```c
// speech_audio.c:214（WebSocket 回调上下文）
omni_audio_delta_post_from_callback(b64) {
    copy = heap_caps_malloc(len+1, PSRAM);    // 复制 Base64 到 PSRAM
    xQueueSend(g_omni_audio_delta_queue, &item, 10);  // 入队
}
```

```c
// speech_audio.c:108（omni_audio_decode_task，独立任务）
omni_audio_decode_task() {
    xQueueReceive(g_omni_audio_delta_queue, &item, portMAX_DELAY);
    app_base64_decode(item.b64_data, ..., pcm_buf, &out_len);  // Base64 → PCM

    if (!g_audio_playback_started) {
        // 预缓冲阶段：攒够 3 个包再开始播放
        omni_pending_audio_push(pcm_buf, out_len);
        g_pending_audio_count: 0 → 1 → 2 → 3
        if (g_pending_audio_count >= 3) {
            omni_pending_audio_flush_to_speaker();  // 一次性刷新
            g_audio_playback_started: false → true
            g_has_audio_reply: false → true
        }
    } else {
        // 流式播放：直接送入扬声器队列
        speaker_stream_enqueue_take_buffer(pcm_buf, out_len);
    }
}
```

**④ Omni 内部变化：**
```
g_audio_delta_count: 0 → 1 → 2 → ... → N
g_has_audio_reply: false → true     // 第一个包成功入队扬声器时
```

**为什么要预缓冲 3 个包：** 如果解码一个就播放一个，网络抖动会导致播放断断续续。攒够 3 个包让扬声器队列有足够数据，播放更流畅。

---

### T+22s：Omni 响应完成

```c
// speech_omni.c:402
if (type == "response.done") {
    g_response_done = true;
}
```

**④ Omni 内部变化：**
```
g_response_done: false → true
```

---

### T+22s~T+24s：等待音频播放完成

`wait_response_done_and_audio_idle()` 同时等待两个条件：

```c
// 条件 1：Omni 响应完成
g_response_done == true              ✅ (T+22s 已满足)

// 条件 2：扬声器队列已空
speaker_stream_is_idle() == true     // speaker_stream_task 持续消费队列
                                     // 队列排空 + I2S DMA 完成 → idle=true ✅
```

两个条件都满足后：

```c
// speech_realtime.c:196
if (wait_response_done_and_audio_idle(RESPONSE_WAIT_MS)) {
    g_is_followup_turn = true;                   // 标记为追问轮次
    if (g_has_audio_reply) {
        speech_post_event(EVENT_TTS_FINISHED);   // 有音频回复
    } else {
        speech_post_event(EVENT_CONVERSATION_TIMEOUT);  // 无音频
    }
}
```

**⑥ app_state 变化（EVENT_TTS_FINISHED → APP_EVT_TTS_FINISHED）：**
```
conversation: RECORDING → FOLLOWUP_WAITING
```

**为什么进入 FOLLOWUP_WAITING 而不是 IDLE：** 用户可能还想继续对话（追问）。

---

### T+24s：实时任务 cleanup

```c
// speech_realtime.c:212
cleanup:
    omni_audio_delta_queue_reset();
    omni_pending_audio_reset();
    speech_omni_release_used_client(client, using_shared_client);  // 释放但不关闭连接
    app_free(pre_speech_cache);
    app_free(audio_buffer);
    g_realtime_speech_task_handle = NULL;
    vTaskDelete(NULL);
```

**④ Omni 内部变化：**
```
g_omni_preconnected: true（不变，连接保留给追问复用）
g_ws_connected: true（不变）
其他标志被重置为 false
```

---

### T+24s~T+27s：追问窗口

`handle_system_state_logic()` 每 250ms 检查：

```c
// main.c:463
if (state.omni == OMNI_PRECONNECTED && state.conversation == CONV_IDLE) {
    // 当前 conversation == FOLLOWUP_WAITING，不是 IDLE，不执行
}
```

追问期间如果用户再次说话 → TCP 服务器发送 `realtime` 命令 →
启动新的 `realtime_speech_recognition_task`（追问轮次，超时 3s）。

---

### T+27s：追问超时

```c
// speech_realtime.c:172
if (wait_speak_ms >= current_wait_user_speak_timeout_ms) {  // 3000ms
    g_is_followup_turn = false;
    speech_post_event(EVENT_CONVERSATION_TIMEOUT);
    goto cleanup;
}
```

**⑥ app_state 变化（APP_EVT_CONVERSATION_TIMEOUT）：**
```
conversation: FOLLOWUP_WAITING → IDLE
```

---

### T+27.1s：自动恢复唤醒监听

```c
// main.c:463
if (state.omni == OMNI_PRECONNECTED && state.conversation == CONV_IDLE) {
    app_state_dispatch(APP_EVT_WAKEUP_LISTEN_REQUEST);
    if (app_conversation_is(CONV_WAKEUP_LISTENING)) {
        start_voice_wakeup_task();       // 新的唤醒任务
    }
}
```

**⑥ app_state 变化：**
```
conversation: IDLE → WAKEUP_LISTENING
```

**④ micro 变化：** 新的唤醒任务调用 `micro_init()`，但 `s_micro_state` 已经是 `MICRO_READY`，`micro_init_locked()` 检测到 I2S 和采集任务都已存在，直接返回 `ESP_OK`，不重复初始化。

**系统回到唤醒监听状态，等待下一次唤醒词。整个对话流程完成。**

---

## 异常场景：WiFi 断开

### 级联回退

```c
// wifi.c:107
case WIFI_EVENT_STA_DISCONNECTED:
    wifi_update_state(WIFI_STATE_DISCONNECTED);
```

```c
// app_state.c:146
case APP_EVT_WIFI_DISCONNECTED:
    s_state.wifi = WIFI_DISCONNECTED;
    s_state.tcp = TCP_DISCONNECTED;      // 级联回退
    s_state.mqtt = MQTT_DISCONNECTED;
    s_state.omni = OMNI_NOT_READY;
    if (s_state.conversation != CONV_IDLE) {
        s_state.conversation = CONV_IDLE;
    }
```

**为什么级联：** WiFi 断开 = 底层网络不可用，TCP/MQTT/Omni 不可能保持连接。

### 自动恢复

WiFi 重新获取 IP 后，`handle_system_state_logic()` 自动重连：

```c
// TCP 重连
if (state.wifi == WIFI_GOT_IP && state.tcp == TCP_DISCONNECTED && g_network_services_started) {
    try_connect_to_server();
}

// MQTT 重连
if (state.wifi == WIFI_GOT_IP && state.mqtt == MQTT_DISCONNECTED &&
    mqtt_client_get_state() == MQTT_STATE_IDLE) {
    mqtt_connect_once();
}

// Omni 重连
if (state.preinit_done && state.mqtt == MQTT_CONNECTED &&
    state.omni == OMNI_NOT_READY) {
    start_omni_preconnect();
}

// 唤醒监听恢复
if (state.omni == OMNI_PRECONNECTED && state.conversation == CONV_IDLE) {
    start_voice_wakeup_task();
}
```

**整个恢复过程自动完成，不需要人工干预。**
