# 项目完整运行流程 — 从启动到对话结束

本文档追踪系统从上电到一次完整语音对话结束的**每一步状态变化**，
解释"为什么会变"和"变了之后触发什么"。

---

## 总览：状态流转全景

```
                         ┌─────────────────────────────────────────┐
                         │            系统初始化阶段               │
                         │  app_main → worker → NVS → SD → WiFi   │
                         └──────────────┬──────────────────────────┘
                                        │
                         ┌──────────────▼──────────────────────────┐
                         │          网络建立阶段                   │
                         │  WiFi GOT_IP → TCP 连接 → MQTT 连接     │
                         └──────────────┬──────────────────────────┘
                                        │
                         ┌──────────────▼──────────────────────────┐
                         │          Omni 预连接阶段                │
                         │  preinit_done + MQTT_CONNECTED          │
                         │  → Omni WebSocket 预连接                │
                         └──────────────┬──────────────────────────┘
                                        │
                         ┌──────────────▼──────────────────────────┐
                         │          唤醒监听阶段                   │
                         │  CONV_IDLE → CONV_WAKEUP_LISTENING      │
                         │  → voice_wakeup_task (WakeNet)          │
                         └──────────────┬──────────────────────────┘
                                        │ 检测到唤醒词
                         ┌──────────────▼──────────────────────────┐
                         │          唤醒响应阶段                   │
                         │  → CONV_PLAYING_PROMPT → 播放提示音     │
                         └──────────────┬──────────────────────────┘
                                        │ 提示音播完
                         ┌──────────────▼──────────────────────────┐
                         │          实时语音识别阶段               │
                         │  CONV_RECORDING → 麦克风采集 → VAD      │
                         │  → 音频流式发送到 Omni                  │
                         └──────────────┬──────────────────────────┘
                                        │ 服务器开始回复
                         ┌──────────────▼──────────────────────────┐
                         │          TTS 播放阶段                   │
                         │  Base64 音频 → 解码 → 扬声器播放        │
                         └──────────────┬──────────────────────────┘
                                        │ TTS 播完
                         ┌──────────────▼──────────────────────────┐
                         │          追问等待阶段                   │
                         │  CONV_FOLLOWUP_WAITING                  │
                         │  → 用户说话: 回到"实时语音识别"         │
                         │  → 超时: CONV_IDLE → 回到"唤醒监听"     │
                         └─────────────────────────────────────────┘
```

---

## 阶段一：系统初始化

### 步骤 1.1：app_main 启动

```
时间线：上电 → app_main()
```

```c
// main.c:538
void app_main(void)
{
    async_log_init();                    // ① 异步日志初始化
    system_event_group = xEventGroupCreate();  // ② 创建系统事件组
    LCD_Init();                          // ③ LCD 硬件初始化
    xTaskCreate("ui_task", core=1);      // ④ 启动 UI 任务
    xTaskCreate("worker", core=0);       // ⑤ 启动 Worker 任务
}
```

**为什么这样做：**
- `async_log_init()` 必须最先调用，这样后续所有 ESP_LOG 都走异步队列，不阻塞任务
- `system_event_group` 是全系统的事件总线，所有模块通过它传递瞬时事件
- UI 任务放在 Core 1，与音频/网络任务隔离，避免 LVGL 渲染抢占音频实时性

**此时 app_state 状态：**
```
wifi=DISCONNECTED  tcp=DISCONNECTED  mqtt=DISCONNECTED
omni=NOT_READY  conversation=IDLE  preinit_done=false
```

---

### 步骤 1.2：Worker 任务初始化

```c
// main.c:473
static void app_worker_task(void *pvParameters)
{
    nvs_flash_init();                    // ① NVS 初始化
    init_sd_card();                      // ② SD 卡挂载
    app_state_init();                    // ③ 状态机初始化（重置所有状态）
    app_state_dispatch(APP_EVT_START);   // ④ 触发 START 事件
    wifi_manager_init();                 // ⑤ WiFi 驱动初始化
    wifi_manager_connect("yuan", "12345678");  // ⑥ 发起 WiFi 连接
    start_system_preinit();              // ⑦ 启动音频预初始化
    // → 进入主事件循环
}
```

**APP_EVT_START 触发的状态变化：**

```c
// app_state.c:129
case APP_EVT_START:
    s_state.error = false;
    if (s_state.wifi == WIFI_DISCONNECTED) {
        s_state.wifi = WIFI_CONNECTING;      // ← wifi: DISCONNECTED → CONNECTING
    }
```

**为什么：** START 事件表示系统启动，WiFi 进入 CONNECTING 状态表示"正在尝试连接"。

**此时 app_state 状态：**
```
wifi=CONNECTING  tcp=DISCONNECTED  mqtt=DISCONNECTED
omni=NOT_READY  conversation=IDLE  preinit_done=false
```

---

### 步骤 1.3：音频预初始化

```c
// main.c:78
static void system_preinit_task(void *pvParameters)
{
    micro_init();                        // ① I2S 麦克风初始化 + 环形缓冲 + 采集任务
    speaker_start_stream_task(24000);    // ② I2S 扬声器初始化 + 流任务
    app_state_dispatch(APP_EVT_PREINIT_DONE);  // ③ 通知预初始化完成
    xEventGroupSetBits(system_event_group, EVENT_PREINIT_DONE);  // ④ 设置事件位
    vTaskDelete(NULL);
}
```

**APP_EVT_PREINIT_DONE 触发的状态变化：**

```c
// app_state.c:202
case APP_EVT_PREINIT_DONE:
    s_state.preinit_done = true;         // ← preinit_done: false → true
```

**为什么：** 麦克风和扬声器是语音对话的硬件基础。`preinit_done` 是启动 Omni 预连接的前置条件之一。

---

## 阶段二：网络建立

### 步骤 2.1：WiFi 获取 IP

WiFi 驱动收到 `IP_EVENT_STA_GOT_IP` 事件时：

```c
// wifi.c:153
if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
    s_wifi.retry_count = 0;
    s_wifi.connecting = false;
    s_wifi.connected = true;
    wifi_update_state(WIFI_STATE_GOT_IP);  // ← 触发状态更新
}
```

```c
// wifi.c:59
static void wifi_update_state(WIFI_STATE new_state)
{
    s_wifi.state = new_state;
    switch (new_state) {
        case WIFI_STATE_GOT_IP:
            app_state_dispatch(APP_EVT_WIFI_CONNECTED);  // ← 直接 dispatch
            break;
    }
}
```

**APP_EVT_WIFI_CONNECTED 触发的状态变化：**

```c
// app_state.c:141
case APP_EVT_WIFI_CONNECTED:
    s_state.wifi = WIFI_GOT_IP;          // ← wifi: CONNECTING → GOT_IP
    s_state.error = false;
```

**为什么：** 拿到 IP 意味着网络层就绪，可以启动 TCP 和 MQTT。

**此时 app_state 状态：**
```
wifi=GOT_IP  tcp=DISCONNECTED  mqtt=DISCONNECTED
omni=NOT_READY  conversation=IDLE  preinit_done=取决于音频初始化是否完成
```

---

### 步骤 2.2：启动网络服务

`handle_system_state_logic()` 每 250ms 执行一次，检测到 WiFi 就绪后：

```c
// main.c:393
start_network_services_once();
```

```c
// main.c:166
static void start_network_services_once(void)
{
    if (g_network_services_started) return;  // 只执行一次
    if (!app_wifi_is_ready()) return;        // WiFi 未就绪则跳过

    g_network_services_started = true;

    app_state_dispatch(APP_EVT_TCP_CONNECTING);    // ① TCP 进入 CONNECTING
    tcp_client_init(tcp_state_handler, tcp_data_handler);
    tcp_server_ip_load_from_nvs();
    try_connect_to_server();                       // ② 尝试连接 TCP 服务器

    mqtt_connect_once();                           // ③ 启动 MQTT 连接
}
```

**APP_EVT_TCP_CONNECTING 触发的状态变化：**

```c
// app_state.c:165
case APP_EVT_TCP_CONNECTING:
    if (s_state.wifi == WIFI_GOT_IP) {
        s_state.tcp = TCP_CONNECTING;    // ← tcp: DISCONNECTED → CONNECTING
    }
```

**MQTT 连接过程（mqtt_client_connect 内部）：**

```c
// mqtt.c:887
void mqtt_client_connect(void)
{
    if (!app_state_is_wifi_ready()) return;  // WiFi 未就绪则跳过
    if (s_mqtt.client == NULL) mqtt_client_init();  // 自动初始化
    if (s_mqtt.connected) return;
    if (s_mqtt.started) return;

    app_state_dispatch(APP_EVT_MQTT_CONNECTING);  // ← MQTT 进入 CONNECTING
    esp_mqtt_client_start(s_mqtt.client);
    s_mqtt.started = true;
}
```

**APP_EVT_MQTT_CONNECTING 触发的状态变化：**

```c
// app_state.c:186
case APP_EVT_MQTT_CONNECTING:
    if (s_state.wifi == WIFI_GOT_IP) {
        s_state.mqtt = MQTT_CONNECTING;  // ← mqtt: DISCONNECTED → CONNECTING
    }
```

**此时 app_state 状态：**
```
wifi=GOT_IP  tcp=CONNECTING  mqtt=CONNECTING
omni=NOT_READY  conversation=IDLE
```

---

### 步骤 2.3：TCP 连接成功

TCP 连接成功后，`tcp_state_handler` 回调被调用：

```c
// tcp.c:543
void tcp_state_handler(TCP_STATE state) {
    switch (state) {
        case TCP_STATE_CONNECTED:
            xEventGroupSetBits(system_event_group, EVENT_TCP_CONNECTED);
            break;
    }
}
```

Worker 事件循环收到 `EVENT_TCP_CONNECTED`：

```c
// main.c:276
if (bits & EVENT_TCP_CONNECTED) {
    app_state_dispatch(APP_EVT_TCP_CONNECTED);
}
```

**APP_EVT_TCP_CONNECTED 触发的状态变化：**

```c
// app_state.c:171
case APP_EVT_TCP_CONNECTED:
    if (s_state.wifi == WIFI_GOT_IP) {
        s_state.tcp = TCP_CONNECTED;     // ← tcp: CONNECTING → CONNECTED
    }
```

---

### 步骤 2.4：MQTT 连接成功

MQTT 连接成功后，`mqtt_event_handler` 回调被调用：

```c
// mqtt.c:311
case MQTT_EVENT_CONNECTED:
    s_mqtt.connected = true;
    app_state_dispatch(APP_EVT_MQTT_CONNECTED);  // ← 直接 dispatch
    // 自动订阅控制主题、属性主题...
```

**APP_EVT_MQTT_CONNECTED 触发的状态变化：**

```c
// app_state.c:192
case APP_EVT_MQTT_CONNECTED:
    if (s_state.wifi == WIFI_GOT_IP) {
        s_state.mqtt = MQTT_CONNECTED;   // ← mqtt: CONNECTING → CONNECTED
    }
```

**此时 app_state 状态：**
```
wifi=GOT_IP  tcp=CONNECTED  mqtt=CONNECTED
omni=NOT_READY  conversation=IDLE
```

---

## 阶段三：Omni 预连接

### 步骤 3.1：触发预连接

`handle_system_state_logic()` 检测到所有前置条件满足：

```c
// main.c:437
if (state.preinit_done &&                              // 音频初始化完成
    (state.mqtt == MQTT_CONNECTED || mqtt_client_is_connected()) &&  // MQTT 已连接
    state.omni == OMNI_NOT_READY &&                    // Omni 尚未预连接
    !g_omni_preconnect_started) {                      // 未重复触发
    start_omni_preconnect();
}
```

**为什么需要这三个前置条件：**
- `preinit_done`：麦克风和扬声器必须就绪，预连接完成后就能立即开始对话
- `MQTT_CONNECTED`：MQTT 是设备与云平台的控制通道，预连接期间可能需要上报状态
- `OMNI_NOT_READY`：避免重复触发

```c
// main.c:134
static void start_omni_preconnect(void)
{
    g_omni_preconnect_started = true;
    app_state_dispatch(APP_EVT_OMNI_PRECONNECTING);
    speech_omni_prepare_connection_async();  // 异步启动预连接任务
}
```

**APP_EVT_OMNI_PRECONNECTING 触发的状态变化：**

```c
// app_state.c:211
case APP_EVT_OMNI_PRECONNECTING:
    if (s_state.preinit_done && s_state.wifi == WIFI_GOT_IP) {
        s_state.omni = OMNI_PRECONNECTING;  // ← omni: NOT_READY → PRECONNECTING
    }
```

---

### 步骤 3.2：Omni WebSocket 连接建立

`omni_prepare_task` 在后台执行：

```c
// speech_omni.c (omni_prepare_task)
speech_omni_connect_new(&client);  // 建立 WebSocket 连接
// 内部：SNTP 时间同步 → TLS 握手 → WebSocket 连接 → 发送 session.update
g_omni_preconnected = true;        // 标记预连接完成
```

---

### 步骤 3.3：检测预连接完成

`handle_system_state_logic()` 持续轮询：

```c
// main.c:447
if (state.omni == OMNI_PRECONNECTING) {
    if (speech_omni_is_preconnected()) {     // 检查 g_omni_preconnected 标志
        app_state_dispatch(APP_EVT_OMNI_PRECONNECTED);

        if (app_conversation_is(CONV_WAKEUP_LISTENING)) {
            start_voice_wakeup_task();       // 预连接成功后启动唤醒监听
        }
    }
}
```

**APP_EVT_OMNI_PRECONNECTED 触发的状态变化：**

```c
// app_state.c:217
case APP_EVT_OMNI_PRECONNECTED:
    s_state.omni = OMNI_PRECONNECTED;        // ← omni: PRECONNECTING → PRECONNECTED
    if (s_state.conversation == CONV_IDLE) {
        s_state.conversation = CONV_WAKEUP_LISTENING;  // ← conversation: IDLE → WAKEUP_LISTENING
    }
```

**为什么自动进入 WAKEUP_LISTENING：** Omni 预连接完成后，系统已具备对话能力，应立即开始监听唤醒词。

**此时 app_state 状态：**
```
wifi=GOT_IP  tcp=CONNECTED  mqtt=CONNECTED
omni=PRECONNECTED  conversation=WAKEUP_LISTENING
```

---

## 阶段四：唤醒监听

### 步骤 4.1：voice_wakeup_task 启动

```c
// main.c:454 (handle_system_state_logic)
if (app_conversation_is(CONV_WAKEUP_LISTENING)) {
    start_voice_wakeup_task();
}
```

`voice_wakeup_task` 内部：

```c
// speech_wakeup.c:63
void voice_wakeup_task(void *pvParameters)
{
    // 1. 初始化 ESP-SR AFE（音频前端）
    afe_config = afe_config_init("M", models, AFE_TYPE_SR, AFE_MODE_LOW_COST);
    afe_config->wakenet_init = true;       // 启用 WakeNet 唤醒词检测
    afe_config->aec_init = false;          // 不需要回声消除（无扬声器播放时）
    afe_config->vad_init = false;          // 不用内置 VAD（用自定义 VAD）

    // 2. 主循环：持续从麦克风读取音频并送入 AFE
    while (!wake_detected) {
        micro_read(mic_buffer, feed_chunksize);     // 从环形缓冲读取 PCM
        afe_handle->feed(afe_data, feed_buff);      // 送入 AFE
        res = afe_handle->fetch(afe_data);          // 获取检测结果

        if (res != NULL && res->wakeup_state == WAKENET_DETECTED) {
            wake_detected = true;
            speech_post_event(EVENT_VOICE_WAKEUP_DETECTED);  // 投递唤醒事件
            break;
        }
    }
    // 3. 清理资源，任务自删除
    vTaskDelete(NULL);
}
```

**为什么用 AFE 而不是直接用 WakeNet：** AFE（Audio Front End）包含降噪、增益控制等预处理，提高唤醒准确率。

**为什么任务自删除：** 唤醒词检测是一次性的——检测到唤醒词后，这个任务就完成了，下次唤醒由新的任务实例负责。

---

## 阶段五：唤醒响应

### 步骤 5.1：收到唤醒事件

Worker 事件循环收到 `EVENT_VOICE_WAKEUP_DETECTED`：

```c
// main.c:315
if (bits & EVENT_VOICE_WAKEUP_DETECTED) {
    app_state_dispatch(APP_EVT_WAKEUP_DETECTED);

    if (app_conversation_is(CONV_PLAYING_PROMPT)) {
        start_wakeup_prompt_task();    // 启动提示音播放任务
    }
}
```

**APP_EVT_WAKEUP_DETECTED 触发的状态变化：**

```c
// app_state.c:245
case APP_EVT_WAKEUP_DETECTED:
    if (s_state.omni == OMNI_PRECONNECTED &&
        (s_state.conversation == CONV_IDLE ||
         s_state.conversation == CONV_WAKEUP_LISTENING ||
         s_state.conversation == CONV_FOLLOWUP_WAITING)) {
        s_state.conversation = CONV_PLAYING_PROMPT;  // ← conversation → PLAYING_PROMPT
    }
```

**为什么前置条件检查 `omni == OMNI_PRECONNECTED`：** 如果 Omni 连接断了，语音对话无法进行，不应进入提示音状态。

**此时 app_state 状态：**
```
conversation=PLAYING_PROMPT
```

---

### 步骤 5.2：播放唤醒提示音

```c
// main.c:217
static void wakeup_prompt_task(void *pvParameters)
{
    play_normal_pcm_file(MOUNT_POINT "/gansha.pcm");  // 播放 SD 卡上的提示音
    vTaskDelay(pdMS_TO_TICKS(80));                     // 等待 80ms 确保播放完成

    app_state_dispatch(APP_EVT_PROMPT_FINISHED);       // 通知提示音播放完成

    xEventGroupSetBits(system_event_group, EVENT_RECV_REALTIME_SPEECH);  // 触发实时语音
    vTaskDelete(NULL);
}
```

**APP_EVT_PROMPT_FINISHED 触发的状态变化：**

```c
// app_state.c:254
case APP_EVT_PROMPT_FINISHED:
    if (s_state.conversation == CONV_PLAYING_PROMPT) {
        s_state.conversation = CONV_RECORDING;  // ← PLAYING_PROMPT → RECORDING
    }
```

---

## 阶段六：实时语音识别

### 步骤 6.1：启动实时语音任务

Worker 收到 `EVENT_RECV_REALTIME_SPEECH`：

```c
// main.c:327
if (bits & EVENT_RECV_REALTIME_SPEECH) {
    app_state_dispatch(APP_EVT_REALTIME_SPEECH_START);

    if (app_conversation_is(CONV_RECORDING)) {
        start_realtime_speech_recognition_task();  // 启动实时语音任务
    }
}
```

---

### 步骤 6.2：等待用户说话 + 音频采集

```c
// speech_realtime.c:25
void realtime_speech_recognition_task(void *pvParameters)
{
    omni_reset_turn_state();             // 重置所有 Omni 状态标志

    // 获取 Omni WebSocket 客户端（优先复用预连接）
    speech_omni_acquire_client(&client, &using_shared_client);

    // 分配音频缓冲
    audio_buffer = malloc(FRAME_SAMPLES * sizeof(int16_t));         // 640 采样 = 40ms
    pre_speech_cache = heap_caps_malloc(8 帧缓冲, PSRAM);          // 预语音缓存

    // 确定等待超时（首轮 8s，追问轮 3s）
    current_wait_user_speak_timeout_ms =
        g_is_followup_turn ? 3000 : 8000;

    while (1) {
        micro_read(audio_buffer, FRAME_SAMPLES);    // 从环形缓冲读取 40ms 音频

        // 写入预语音缓存（环形缓冲，保留最近 8 帧）
        memcpy(pre_speech_cache + cache_pos * FRAME_SAMPLES, audio_buffer, ...);

        is_voice = micro_voice(audio_buffer, FRAME_SAMPLES, 0);  // VAD 判断

        if (!voice_started) {
            if (is_voice) {
                // 检测到语音！先发送缓存的前 8 帧（避免丢失语音开头）
                voice_started = true;
                for (k = 0; k < cache_count; k++) {
                    speech_omni_send_audio_append(client, 缓存帧, FRAME_SAMPLES);
                }
            } else if (超时) {
                speech_post_event(EVENT_CONVERSATION_TIMEOUT);  // 用户未说话，超时
                goto cleanup;
            }
            continue;
        }

        // 语音已开始，持续发送音频到 Omni
        speech_omni_send_audio_append(client, audio_buffer, FRAME_SAMPLES);

        // 检查服务器是否已开始响应（停止发送）
        if (g_server_speech_stopped || g_input_audio_committed || g_response_started) {
            break;
        }
    }
    // ... 等待响应完成 ...
}
```

**为什么需要预语音缓存：** VAD 判断"有语音"时，语音已经开始了几帧。如果不缓存前几帧，发送给 Omni 的音频会丢失开头，导致识别不准确。

**为什么检测到语音后先发缓存：** 把之前缓存的 8 帧（320ms）先发出去，补全语音开头。

---

### 步骤 6.3：音频流式发送到 Omni

```c
// speech_omni.c (speech_omni_send_audio_append)
esp_err_t speech_omni_send_audio_append(client, pcm, sample_count)
{
    // PCM → Base64 编码
    app_base64_encode(pcm_bytes, pcm_len, b64, &out_len);

    // 构造 JSON 消息
    cJSON_AddStringToObject(root, "type", "input_audio_buffer.append");
    cJSON_AddStringToObject(root, "audio", b64);

    // 通过 WebSocket 发送
    ws_send_json(client, root);
}
```

---

### 步骤 6.4：Omni 服务器处理

服务器通过 WebSocket 返回一系列事件，由 `websocket_event_handler` 接收，
再由 `omni_handle_event_json` 解析：

```c
// speech_omni.c:344
static void omni_handle_event_json(const char *json_str)
{
    cJSON *type = cJSON_GetObjectItem(root, "type");

    if (type == "conversation.item.input_audio_transcription.completed") {
        // ① 用户语音识别结果
        strncpy(g_last_user_asr, transcript, ...);
    }
    else if (type == "response.created") {
        // ② 服务器开始生成响应
        g_response_started = true;
    }
    else if (type == "input_audio_buffer.speech_stopped") {
        // ③ 服务器检测到用户停止说话
        g_server_speech_stopped = true;
    }
    else if (type == "input_audio_buffer.committed") {
        // ④ 服务器确认音频已提交
        g_input_audio_committed = true;
    }
    else if (type == "response.audio.delta") {
        // ⑤ TTS 音频片段（Base64 编码）
        omni_audio_delta_post_from_callback(delta);  // → 入队解码
    }
    else if (type == "response.audio_transcript.done") {
        // ⑥ 机器人语音识别结果
        strncpy(g_last_bot_asr, transcript, ...);
    }
    else if (type == "response.done") {
        // ⑦ 响应完成
        g_response_done = true;
    }
}
```

**事件顺序（典型流程）：**
```
① 用户 ASR → ② response.created → ③ speech_stopped → ④ committed
→ ⑤ audio.delta (多次) → ⑥ bot ASR → ⑦ response.done
```

---

### 步骤 6.5：TTS 音频解码管道

`response.audio.delta` 事件携带 Base64 编码的 TTS 音频片段：

```c
// speech_audio.c:214 (WebSocket 回调上下文)
bool omni_audio_delta_post_from_callback(const char *b64)
{
    // 1. 复制 Base64 字符串到 PSRAM
    copy = heap_caps_malloc(len + 1, PSRAM);
    memcpy(copy, b64, len + 1);

    // 2. 入队（非阻塞，超时 10ms）
    item.b64_data = copy;
    xQueueSend(g_omni_audio_delta_queue, &item, 10);
}
```

```c
// speech_audio.c:108 (omni_audio_decode_task，独立任务)
static void omni_audio_decode_task(void *pvParameters)
{
    while (1) {
        xQueueReceive(g_omni_audio_delta_queue, &item, portMAX_DELAY);

        // 1. Base64 解码为 PCM
        app_base64_decode(item.b64_data, item.b64_len, pcm_buf, &out_len);

        // 2. 预缓冲策略：前 3 个包先缓存，减少播放卡顿
        if (!g_audio_playback_started) {
            if (!omni_pending_audio_push(pcm_buf, out_len)) {
                speaker_stream_enqueue_take_buffer(pcm_buf, out_len);
                g_audio_playback_started = true;
            } else {
                if (g_pending_audio_count >= 3) {
                    omni_pending_audio_flush_to_speaker();  // 一次性刷新到扬声器
                }
            }
        } else {
            // 3. 直接送入扬声器队列
            speaker_stream_enqueue_take_buffer(pcm_buf, out_len);
        }
    }
}
```

**为什么预缓冲 3 个包：** 如果解码一个包就播放一个包，网络抖动会导致播放断断续续。缓存 3 个包后一次性送入扬声器队列，让队列有足够数据，播放更流畅。

---

## 阶段七：TTS 播放完成

### 步骤 7.1：等待响应完成

`realtime_speech_recognition_task` 在发送完音频后，等待 Omni 响应：

```c
// speech_realtime.c:196
if (wait_response_done_and_audio_idle(RESPONSE_WAIT_MS)) {
    g_is_followup_turn = true;           // 标记为追问轮次

    if (g_has_audio_reply) {
        speech_post_event(EVENT_TTS_FINISHED);      // 有音频回复 → TTS 完成
    } else {
        speech_post_event(EVENT_CONVERSATION_TIMEOUT);  // 无音频 → 超时
    }
} else {
    g_is_followup_turn = false;
    speech_post_event(EVENT_CONVERSATION_TIMEOUT);  // 等待超时
}
```

**`wait_response_done_and_audio_idle` 做了什么：** 同时等待两个条件：
1. `g_response_done == true`（Omni 服务器确认响应完成）
2. `speaker_stream_is_idle() == true`（扬声器队列已空，所有音频播放完毕）

**为什么两者都要等：** 如果只等 `response_done`，扬声器可能还在播放缓存的音频；如果只等 `speaker_idle`，可能 Omni 还没发完所有音频。

---

### 步骤 7.2：TTS_FINISHED 事件

Worker 收到 `EVENT_TTS_FINISHED`：

```c
// main.c:335
if (bits & EVENT_TTS_FINISHED) {
    app_state_dispatch(APP_EVT_TTS_FINISHED);
}
```

**APP_EVT_TTS_FINISHED 触发的状态变化：**

```c
// app_state.c:288
case APP_EVT_TTS_FINISHED:
    if (s_state.conversation == CONV_PLAYING_TTS ||
        s_state.conversation == CONV_RECORDING ||
        s_state.conversation == CONV_WAITING_RESPONSE) {
        s_state.conversation = CONV_FOLLOWUP_WAITING;  // ← → FOLLOWUP_WAITING
    }
```

**为什么进入 FOLLOWUP_WAITING 而不是 IDLE：** 用户可能还想继续对话（追问）。进入追问等待状态，给用户一个继续说话的窗口。

**此时 app_state 状态：**
```
conversation=FOLLOWUP_WAITING
```

---

## 阶段八：追问等待

### 步骤 8.1：自动重新进入唤醒监听

`handle_system_state_logic()` 每 250ms 执行：

```c
// main.c:463
if (state.omni == OMNI_PRECONNECTED &&
    state.conversation == CONV_IDLE) {
    app_state_dispatch(APP_EVT_WAKEUP_LISTEN_REQUEST);

    if (app_conversation_is(CONV_WAKEUP_LISTENING)) {
        start_voice_wakeup_task();
    }
}
```

**注意：** 这里检查的是 `CONV_IDLE`，而当前状态是 `CONV_FOLLOWUP_WAITING`，
所以不会立即触发。追问等待期间，系统等待用户再次说话。

---

### 步骤 8.2a：用户再次说话 → 追问

如果用户在追问窗口内（3 秒）再次说话，Omni 服务器会通过 TCP 发送 `realtime` 命令，
或者 `handle_system_state_logic` 检测到需要重新启动实时语音。

实际上，追问轮次的触发是通过 `realtime_speech_recognition_task` 的再次调用：

```c
// speech_realtime.c:108
current_wait_user_speak_timeout_ms =
    g_is_followup_turn ? NEXT_TURN_WAIT_USER_SPEAK_TIMEOUT_MS   // 追问轮: 3s
                       : FIRST_TURN_WAIT_USER_SPEAK_TIMEOUT_MS; // 首轮: 8s
```

追问轮次等待时间更短（3s vs 8s），因为用户已经知道设备在听。

---

### 步骤 8.2b：超时 → 回到唤醒监听

如果追问窗口内用户没有说话：

```c
// speech_realtime.c:172
if (wait_speak_ms >= current_wait_user_speak_timeout_ms) {
    g_is_followup_turn = false;
    speech_post_event(EVENT_CONVERSATION_TIMEOUT);  // 超时
    goto cleanup;
}
```

Worker 收到 `EVENT_CONVERSATION_TIMEOUT`：

```c
// main.c:346
if (bits & EVENT_CONVERSATION_TIMEOUT) {
    app_state_dispatch(APP_EVT_CONVERSATION_TIMEOUT);
}
```

**APP_EVT_CONVERSATION_TIMEOUT 触发的状态变化：**

```c
// app_state.c:296
case APP_EVT_CONVERSATION_TIMEOUT:
    s_state.conversation = CONV_IDLE;    // ← → IDLE
```

**此时 app_state 状态：**
```
conversation=IDLE
```

`handle_system_state_logic()` 检测到 `CONV_IDLE + OMNI_PRECONNECTED`，
自动回到唤醒监听：

```c
// main.c:463
if (state.omni == OMNI_PRECONNECTED && state.conversation == CONV_IDLE) {
    app_state_dispatch(APP_EVT_WAKEUP_LISTEN_REQUEST);  // → WAKEUP_LISTENING
    start_voice_wakeup_task();                           // 启动新的唤醒任务
}
```

**循环回到阶段四，等待下一次唤醒。**

---

## 异常场景：WiFi 断开

### WiFi 断开时的级联回退

```c
// wifi.c:114
case WIFI_EVENT_STA_DISCONNECTED:
    wifi_update_state(WIFI_STATE_DISCONNECTED);
    // 自动重试连接...
```

```c
// app_state.c:146
case APP_EVT_WIFI_DISCONNECTED:
    s_state.wifi = WIFI_DISCONNECTED;
    s_state.tcp = TCP_DISCONNECTED;      // TCP 一起回退
    s_state.mqtt = MQTT_DISCONNECTED;    // MQTT 一起回退
    s_state.omni = OMNI_NOT_READY;       // Omni 一起回退
    if (s_state.conversation != CONV_IDLE) {
        s_state.conversation = CONV_IDLE;  // 对话强制结束
    }
```

**为什么级联回退：** WiFi 断开意味着底层网络不可用，TCP/MQTT/Omni 全部不可能保持连接。一次性全部回退，避免各模块分别检测到断开时产生大量冗余事件。

### WiFi 恢复后的自动重连

WiFi 重新获取 IP 后，`handle_system_state_logic()` 的重连逻辑自动触发：

```c
// main.c:407 — TCP 重连
if (state.wifi == WIFI_GOT_IP && state.tcp == TCP_DISCONNECTED && g_network_services_started) {
    try_connect_to_server();
}

// main.c:424 — MQTT 重连
if (state.wifi == WIFI_GOT_IP && state.mqtt == MQTT_DISCONNECTED && !mqtt_client_is_started()) {
    mqtt_connect_once();
}

// main.c:437 — Omni 重连
if (state.preinit_done && state.mqtt == MQTT_CONNECTED && state.omni == OMNI_NOT_READY) {
    start_omni_preconnect();
}

// main.c:463 — 唤醒监听恢复
if (state.omni == OMNI_PRECONNECTED && state.conversation == CONV_IDLE) {
    start_voice_wakeup_task();
}
```

**整个恢复过程是自动的，不需要人工干预。**
