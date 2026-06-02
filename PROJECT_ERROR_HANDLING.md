# 异常场景处理 — 故障反应与恢复机制

本文档列出项目中所有异常场景的处理逻辑：
触发条件 → 状态变化 → 系统反应 → 对应代码。

---

## 一、网络层异常

### 1.1 WiFi 断开

**触发条件：** ESP-IDF WiFi 驱动产生 `WIFI_EVENT_STA_DISCONNECTED`（AP 关闭、信号丢失、密码错误等）

**内部状态机变化：**
```
① WiFi: state → DISCONNECTED → CONNECTING（自动重试）
```

**app_state 级联回退：**
```
wifi:         → DISCONNECTED
tcp:          → DISCONNECTED      （级联）
mqtt:         → DISCONNECTED      （级联）
omni:         → NOT_READY         （级联）
conversation: → IDLE              （级联）
```

**系统行为：**
```c
// wifi.c:107
case WIFI_EVENT_STA_DISCONNECTED:
    s_wifi.ip[0] = '\0';
    wifi_update_state(WIFI_STATE_DISCONNECTED);

    if (s_wifi.retry_count < MAX_CONNECT_RETRY) {  // MAX=6
        esp_wifi_connect();
        s_wifi.retry_count++;
        wifi_update_state(WIFI_STATE_CONNECTING);
    } else {
        ESP_LOGE(TAG, "WiFi reconnect reached max retry");
        // 停留在 DISCONNECTED，不再重试
    }
```

```c
// app_state.c:147 — 级联回退
case APP_EVT_WIFI_DISCONNECTED:
    s_state.wifi = WIFI_DISCONNECTED;
    s_state.tcp = TCP_DISCONNECTED;      // TCP 一起回退
    s_state.mqtt = MQTT_DISCONNECTED;    // MQTT 一起回退
    s_state.omni = OMNI_NOT_READY;       // Omni 一起回退
    if (s_state.conversation != CONV_IDLE) {
        s_state.conversation = CONV_IDLE;
    }
```

**恢复机制：** WiFi 驱动自动重试最多 6 次。拿到 IP 后 `retry_count` 归零。
超过 6 次后需要外部触发 `wifi_manager_connect()` 或重启。

**用户感知：** 对话中断，设备离线。WiFi 恢复后自动重连所有服务。

---

### 1.2 TCP 连接断开

**触发条件（三种）：**

| 触发 | 代码 | 说明 |
|------|------|------|
| 服务器关闭 | tcp.c `recv()` 返回 0 | 正常断开 |
| socket 错误 | tcp.c `recv()` 返回 -1 且 errno 非 EAGAIN | 网络异常 |
| 空闲超时 | tcp.c `TCP_IDLE_TIMEOUT_SEC=10s` 无数据 | 服务器无响应 |

**内部状态机变化：**
```
② TCP: state → DISCONNECTED
```

**app_state 变化：**
```
tcp: → DISCONNECTED
其他维度不变（TCP 与 MQTT 已解耦）
```

**系统行为：**
```c
// tcp.c:217-232 — RX 任务中检测到断开
if (recv_ret == 0) {
    // 服务器关闭
    break;
}
if (recv_ret < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
    // socket 错误
    break;
}
// → tcp_close_socket_if_match() → tcp_update_state(TCP_STATE_DISCONNECTED)
```

**恢复机制：** `handle_system_state_logic()` 每 250ms 检测：
```c
// main.c:407
if (state.wifi == WIFI_GOT_IP &&
    state.tcp == TCP_DISCONNECTED &&
    g_network_services_started) {
    app_state_dispatch(APP_EVT_TCP_CONNECTING);
    try_connect_to_server();  // 无次数限制，持续重试
}
```

`try_connect_to_server()` 有 fallback 机制：先连用户配置的 IP，失败则回退默认 IP（100.99.120.17）。

**用户感知：** TCP 命令通道暂时不可用，但 MQTT 和语音对话不受影响。

---

### 1.3 MQTT 连接断开

**触发条件：** ESP-MQTT 库产生 `MQTT_EVENT_DISCONNECTED`

**内部状态机变化：**
```
③ MQTT: state → IDLE
```

**app_state 变化：**
```
mqtt: → DISCONNECTED
其他维度不变
```

**系统行为：**
```c
// mqtt.c:429
case MQTT_EVENT_DISCONNECTED:
    mqtt_update_state(MQTT_STATE_IDLE);
    // 不调用 esp_mqtt_client_stop()，client 对象保留
```

**恢复机制：**
```c
// main.c:424
if (state.wifi == WIFI_GOT_IP &&
    state.mqtt == MQTT_DISCONNECTED &&
    mqtt_client_get_state() == MQTT_STATE_IDLE) {
    mqtt_connect_once();
    // 内部：检查 client 是否为 NULL，为 NULL 则自动 init
    // 调用 esp_mqtt_client_start() 重新启动
}
```

**特殊情况 — start 失败：**
```c
// mqtt.c:612
ret = esp_mqtt_client_start(s_mqtt.client);
if (ret != ESP_OK) {
    mqtt_update_state(MQTT_STATE_ERROR);
    // MQTT_STATE_ERROR 不通知 app_state
    // 但 state.mqtt 仍为 MQTT_DISCONNECTED
    // 下一轮 handle_system_state_logic 会再次尝试
}
```

**用户感知：** OneNET 云平台暂时不可用，设备属性上报和远程控制中断。语音对话不受影响。

---

### 1.4 Omni WebSocket 断连

**触发条件：** WebSocket 产生 `WEBSOCKET_EVENT_CLOSED` 或 `WEBSOCKET_EVENT_ERROR`

**内部标志变化：**
```
④ Omni: g_ws_connected = false
        g_response_done = true    // 通知 realtime 任务结束等待
```

**系统行为（分两种场景）：**

**场景 A：预连接阶段断开**
```c
// speech_omni.c:669
// omni_prepare_task 中 speech_omni_connect_new() 失败
// 延迟 3s 后任务结束
// handle_system_state_logic() 下次检测到 omni == NOT_READY 会重新触发
```

**场景 B：对话过程中断开**
```c
// speech_realtime.c:115
if (!esp_websocket_client_is_connected(client)) {
    ESP_LOGW(TAG, "Omni 客户端在录音期间断开");
    break;  // 退出录音循环
}
// → cleanup → speech_post_event(EVENT_CONVERSATION_TIMEOUT)
```

**app_state 变化：**
```
conversation: → IDLE
omni: 如果是 WiFi 断开导致 → NOT_READY；否则保持 PRECONNECTED
```

**用户感知：** 当前对话中断。如果 Omni 预连接仍有效，系统自动回到唤醒监听。

---

## 二、语音交互异常

### 2.1 用户不说话（首轮超时）

**触发条件：** realtime 任务等待 8 秒未检测到语音

```c
// speech_realtime.c:108
current_wait_user_speak_timeout_ms =
    g_is_followup_turn ? NEXT_TURN_WAIT_USER_SPEAK_TIMEOUT_MS   // 3s
                       : FIRST_TURN_WAIT_USER_SPEAK_TIMEOUT_MS; // 8s
```

```c
// speech_realtime.c:172
if (wait_speak_ms >= current_wait_user_speak_timeout_ms) {
    g_is_followup_turn = false;
    speech_post_event(EVENT_CONVERSATION_TIMEOUT);
    goto cleanup;
}
```

**app_state 变化：**
```
conversation: → IDLE
```

**用户感知：** 提示音播放后用户没有说话，设备自动回到待唤醒状态。

---

### 2.2 用户不说话（追问超时）

**触发条件：** 追问窗口 3 秒内用户未说话

与首轮超时相同逻辑，但超时时间从 8s 缩短为 3s。

**额外处理：** `g_is_followup_turn = false`，下次对话重新按首轮 8s 等待。

---

### 2.3 Omni 服务器返回错误

**触发条件：** WebSocket 收到 `type == "error"` 的 JSON

```c
// speech_omni.c:410
if (strcmp(type->valuestring, "error") == 0) {
    cJSON *error = cJSON_GetObjectItem(root, "error");
    cJSON *message = error ? cJSON_GetObjectItem(error, "message") : NULL;
    ESP_LOGE(TAG, "Omni 服务器错误: %s", message ? message->valuestring : "未知错误");
    g_response_done = true;
}
```

**系统行为：** `g_response_done = true` 使 realtime 任务结束等待。

```c
// speech_realtime.c:196
if (wait_response_done_and_audio_idle(RESPONSE_WAIT_MS)) {
    if (g_has_audio_reply) {
        speech_post_event(EVENT_TTS_FINISHED);      // 有音频 → 追问
    } else {
        speech_post_event(EVENT_CONVERSATION_TIMEOUT); // 无音频 → 超时
    }
}
```

**用户感知：** 如果服务器错误发生在音频流中间（已有部分 TTS），进入追问等待。如果错误发生在开始前（无音频），对话超时结束。

---

### 2.4 等待 Omni 响应超时

**触发条件：** realtime 任务等待 `response_done + speaker_idle` 超过 25 秒

```c
// speech_realtime.c:196
if (wait_response_done_and_audio_idle(RESPONSE_WAIT_MS)) {
    // 正常路径
} else {
    ESP_LOGW(TAG, "等待 Omni 响应/音频空闲超时");
    g_is_followup_turn = false;
    speech_post_event(EVENT_CONVERSATION_TIMEOUT);
}
```

**app_state 变化：** `conversation → IDLE`

**用户感知：** 用户说了话但服务器没有回复（网络问题或服务器过载），对话超时结束。

---

### 2.5 麦克风读取失败

**触发条件：** `micro_read()` 等待环形缓冲超时（100ms）

```c
// micro.c:875
if (elapsed_ms >= timeout_ms) {
    memset(buffer + i, 0, (sample_count - i) * sizeof(int16_t));  // 填零
    ESP_LOGW(TAG, "micro_read timeout, got=%zu need=%zu", i, sample_count);
    return ESP_ERR_TIMEOUT;
}
```

**realtime 任务的容忍处理：**
```c
// speech_realtime.c:122
mic_ret = micro_read(audio_buffer, FRAME_SAMPLES);
if (mic_ret != ESP_OK) {
    vTaskDelay(pdMS_TO_TICKS(10));
    continue;  // 跳过这一帧，继续录音
}
```

**用户感知：** 偶尔的读取超时不会中断对话。缓冲区填零不会被 VAD 误判为语音。如果麦克风持续失败（硬件问题），录音会不断重试但不会崩溃。

---

### 2.6 麦克风自动重初始化

**触发条件：** `micro_read()` 检测到 `s_micro_state != MICRO_READY`

```c
// micro.c:860
if (s_micro_state != MICRO_READY) {
    ret = micro_init_locked();
    if (ret != ESP_OK) {
        micro_update_state(MICRO_ERROR);
        return ret;
    }
    micro_update_state(MICRO_READY);
}
```

**用户感知：** 如果麦克风 I2S 驱动异常退出，下次读取时会自动尝试重新初始化。

---

## 三、存储与系统异常

### 3.1 NVS 初始化失败

**触发条件：** `nvs_flash_init()` 返回错误

```c
// main.c:477
esp_err_t ret = nvs_flash_init();
if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
    ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());  // 标准恢复：擦除重试
    ret = nvs_flash_init();
}

if (ret != ESP_OK) {
    ESP_LOGE(TAG, "nvs_flash_init failed: %s", esp_err_to_name(ret));
    app_state_dispatch(APP_EVT_ERROR);   // error=true, conversation=IDLE
    return;                               // 退出 worker 任务
}
```

**影响：** NVS 存储 WiFi 配置、TCP 服务器 IP 等。NVS 不可用时这些数据全部丢失。

**用户感知：** 系统完全无法启动网络服务。UI 任务仍在运行（Core 1），但系统处于错误状态。**需要重启或修复 NVS flash。**

---

### 3.2 SD 卡挂载失败

**触发条件：** `esp_vfs_fat_sdmmc_mount()` 返回错误

```c
// sd.c:129
esp_err_t ret = esp_vfs_fat_sdmmc_mount(MOUNT_POINT, &host, &slot_config, &mount_config, &g_card);
if (ret != ESP_OK) {
    if (ret == ESP_FAIL) {
        ESP_LOGE(TAG, "文件系统挂载失败（可能是卡损坏或未格式化）");
    } else {
        ESP_LOGE(TAG, "SD 卡硬件初始化失败（检查接线和电源）");
    }
    return ret;
}
```

**自动恢复：** `reinit_sd_card_if_needed()` 在被调用时按需重试：
```c
// sd.c:515
esp_err_t reinit_sd_card_if_needed(void)
{
    if (g_card == NULL || !check_sd_card_ready()) {
        esp_vfs_fat_sdcard_unmount(MOUNT_POINT);
        g_card = NULL;
        return init_sd_card();
    }
    return ESP_OK;
}
```

**用户感知：** 提示音文件无法播放、录音无法保存。系统不会周期性重试 SD 卡，只在被调用时按需恢复。

---

### 3.3 SD 卡读写失败

**触发条件：** `fopen()` 返回 NULL 或 `fwrite()` 写入不完整

```c
// sd.c:218-242 — WAV 写入失败时的详细诊断
if (f == NULL) {
    ESP_LOGE(TAG, "fopen 失败: %s", strerror(errno));
    // 检查挂载点是否存在、是否为目录、目录是否可写
    diagnose_file_error(filepath);
}
```

**用户感知：** 单次文件操作失败，不影响其他功能。

---

### 3.4 内存分配失败

**通用处理模式（所有模块）：**

```
1. 优先从 PSRAM 分配
2. 失败则回退内部 RAM
3. 都失败则打印详细内存统计，返回 ESP_ERR_NO_MEM
4. 调用方 goto cleanup 释放已分配资源
```

**关键代码示例：**

```c
// micro.c:342 — 环形缓冲分配
void *ptr = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
if (ptr == NULL) {
    ptr = malloc(size);  // 回退内部 RAM
}
if (ptr == NULL) {
    ESP_LOGE(TAG, "alloc failed: total_free=%lu internal=%lu psram=%lu",
             esp_get_free_heap_size(),
             heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    return ESP_ERR_NO_MEM;
}
```

**用户感知：** 内存不足时对应功能失败（音频缓冲区无法分配 → 对话中断），但不会导致系统崩溃。

---

### 3.5 OTA 升级失败

**触发条件：** URL 无效、内存不足、HTTPS 下载失败

```c
// ota.c:63
esp_err_t ota_ret = esp_https_ota(&ota_cfg);
if (ota_ret != ESP_OK) {
    ESP_LOGE(TAG, "升级失败: %s", esp_err_to_name(ota_ret));
    // goto cleanup
}
```

**已知问题：** OTA 失败时没有发送 `APP_EVT_OTA_FINISHED`，`ota_running` 标记不会被重置。

**用户感知：** 升级失败后系统继续运行当前固件。OTA 期间对话被中断（`conversation → IDLE`）。

---

## 四、音频播放异常

### 4.1 扬声器队列满

**触发条件：** PCM 数据入队时队列已满（24 个节点）

```c
// speaker.c:147
if (xQueueSend(g_speaker_queue, &node, pdMS_TO_TICKS(SPEAKER_ENQUEUE_TIMEOUT_MS)) != pdTRUE) {
    ESP_LOGW(TAG, "speaker queue full, dropping frame");
    return false;
}
```

**调用方处理：**
```c
// speaker.c:345
if (!speaker_enqueue_node(&node, pdMS_TO_TICKS(SPEAKER_ENQUEUE_TIMEOUT_MS))) {
    heap_caps_free(pcm_data);  // 丢弃该帧
    return false;
}
```

**用户感知：** 音频播放出现短暂丢帧/卡顿。不会崩溃。

---

### 4.2 I2S 写入错误

**触发条件：** `i2s_channel_write()` 返回非 ESP_OK

```c
// speaker.c:315
esp_err_t ret = i2s_channel_write(i2s_tx_handle, data, len, &bytes_written, pdMS_TO_TICKS(1000));
if (ret != ESP_OK) {
    error_count++;
    if (error_count > 10) {
        return ret;  // 连续 10 次错误才返回
    }
    vTaskDelay(pdMS_TO_TICKS(5));
}
```

**用户感知：** 偶尔的 I2S 错误会被容忍。连续 10 次错误才会中断播放。

---

## 五、异常处理总览

### 状态机级联回退规则

```
WiFi 断开 ──→ TCP + MQTT + Omni + Conversation 全部回退（级联）
TCP 断开  ──→ 仅 TCP 回退（已解耦，不影响 MQTT）
MQTT 断开 ──→ 仅 MQTT 回退
Omni 断开 ──→ Omni + Conversation 回退
超时      ──→ 仅 Conversation 回退
```

### 重连策略对比

| 模块 | 重连触发 | 次数限制 | 重连间隔 |
|------|---------|---------|---------|
| WiFi | 驱动层自动 | 6 次 | 驱动内部退避 |
| TCP | main.c 轮询 | 无限制 | 每 250ms 检测 |
| MQTT | main.c 轮询 | 无限制 | 每 250ms 检测 |
| Omni | main.c 轮询 | 无限制 | 预连接失败后 3s 延迟 |

### 容错设计

| 场景 | 策略 | 效果 |
|------|------|------|
| 麦克风偶尔读取超时 | 跳过该帧继续 | 不中断对话 |
| 扬声器队列满 | 丢弃该帧 | 短暂卡顿但不崩溃 |
| I2S 偶尔写入错误 | 重试最多 10 次 | 容忍硬件抖动 |
| 内存分配失败 | PSRAM → 内部 RAM 回退 | 充分利用两种内存 |
| TCP 服务器连不上 | 回退默认 IP | 保证基本连通性 |

### 已知问题

| 问题 | 位置 | 影响 |
|------|------|------|
| OTA 失败后 `ota_running` 不重置 | ota.c | OTA 失败后系统认为仍在升级 |
| WiFi 超过 6 次重试后不再尝试 | wifi.c | 需要手动重启或重新调用 connect |
| MQTT `STATE_ERROR` 无恢复路径 | mqtt.c | start 失败后需要 disconnect 再重试 |
