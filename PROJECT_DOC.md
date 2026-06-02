# ESP32 AI 语音助手 — 项目架构文档

## 一、项目概述

这是一个基于 **ESP32-S3（带 PSRAM）** 的 AI 语音助手设备。核心能力：

- **离线唤醒词检测**（ESP-SR WakeNet）
- **实时语音对话**（阿里云 DashScope Omni WebSocket）
- **双链路网络**：TCP（自定义业务服务器）+ MQTT（OneNET 云平台）
- **240x280 LCD 触摸屏**（ST7789 + CST816）
- **SD 卡录音存储**
- **OTA 远程升级**

---

## 二、目录结构

```
main/
├── main.c                    # 应用入口，核心状态机和事件循环
├── header.h                  # 全局头文件（事件位、硬件配置、网络配置）
├── log_redirect.h            # ESP_LOG 重定向为异步日志
│
├── app/
│   ├── app_state.c/h         # 全局业务状态管理（五维状态机）
│   └── app_ui_command.c/h    # UI 命令异步处理
│
├── wifi/
│   └── wifi.c/h              # WiFi STA 管理（4 状态状态机）
│
├── tcp/
│   └── tcp.c/h               # TCP 客户端（断线重连、NVS 持久化）
│
├── mqtt/
│   └── mqtt.c/h              # OneNET MQTT 客户端（Token 鉴权、主题管理）
│
├── speech_recognition/
│   ├── speech_recognition.c/h    # 语音模块入口（接口声明）
│   ├── speech_internal.h         # 内部共享头文件（配置、共享变量）
│   ├── speech_omni.c             # Omni WebSocket 连接管理
│   ├── speech_audio.c            # TTS 音频解码管道
│   ├── speech_realtime.c         # 实时语音识别任务
│   ├── speech_wakeup.c           # 离线唤醒词检测
│   └── speech_debug.c            # 调试工具
│
├── micro/
│   └── micro.c/h             # 麦克风模块（I2S 采集、环形缓冲、VAD）
│
├── speaker/
│   └── speaker.c/h           # 扬声器模块（I2S 输出、流式队列播放）
│
├── sd/
│   └── sd.c/h                # SD 卡管理（FAT 文件系统、WAV 录音）
│
├── ota/
│   └── ota.c/h               # OTA 固件升级
│
├── base/
│   ├── lcd.c/h               # LCD 绘图驱动（图形、字体、DMA 传输）
│   ├── lcd_init.c/h          # LCD 底层 SPI 初始化（ST7789）
│   ├── iic.c/h               # I2C 总线驱动
│   ├── touch.c/h             # CST816 触摸屏驱动
│   └── fitter.c/h            # 数字滤波器（低通/高通/均值/中值）
│
├── lvgl_port/
│   └── lvgl_port.c/h         # LVGL 显示和触摸移植层
│
├── ui/
│   ├── custom/               # UI 自定义逻辑
│   └── generated/            # LVGL Guider 自动生成的 UI 代码
│
├── nvs_utils/
│   └── nvs_utils.c/h         # NVS 非易失性存储封装
│
├── async_log/
│   └── async_log.c/h         # 异步日志系统
│
└── utils/
    ├── crypto_utils.c/h      # 加密工具（Base64、HMAC）
    └── mem_utils.c/h         # 内存工具（统一释放）
```

---

## 三、启动流程

```
app_main()
  │
  ├── async_log_init()                    # 初始化异步日志（队列 + 低优先级任务）
  ├── xEventGroupCreate()                 # 创建系统事件组
  ├── LCD_Init()                          # 初始化 LCD 硬件（SPI + ST7789 命令序列）
  │
  ├── xTaskCreate("ui_task", core=1)      # 启动 UI 任务（LVGL 主循环）
  │     ├── lv_init()
  │     ├── lv_port_display_init()        # 双缓冲 PSRAM 显示
  │     ├── lv_port_touch_init()          # CST816 触摸输入
  │     └── while(1) { lv_timer_handler() }
  │
  └── xTaskCreate("worker", core=0)       # 启动核心 Worker 任务
        ├── nvs_flash_init()              # NVS 初始化（失败则中止）
        ├── init_sd_card()                # SD 卡挂载
        ├── app_state_init()              # 状态机初始化
        ├── wifi_manager_init()           # WiFi 驱动初始化
        ├── wifi_manager_connect()        # 连接 WiFi AP
        ├── start_system_preinit()        # 音频预初始化（麦克风 + 扬声器）
        │
        └── while(1) {                    # 主事件循环（200ms 超时）
              xEventGroupWaitBits()
              ├── handle_worker_events()  # 处理瞬时事件
              ├── handle_system_state_logic()  # 状态机逻辑
              └── vTaskDelay(50ms)
            }
```

---

## 四、五维状态机（app_state）

`app_state.c` 是全系统的状态中枢。所有模块通过 `app_state_dispatch(event)` 报告状态变更，不直接修改状态。

### 4.1 状态维度

```
app_state_t {
    wifi_state_t        wifi          # DISCONNECTED / CONNECTING / GOT_IP
    tcp_conn_state_t    tcp           # DISCONNECTED / CONNECTING / CONNECTED
    mqtt_conn_state_t   mqtt          # DISCONNECTED / CONNECTING / CONNECTED
    omni_state_t        omni          # NOT_READY / PRECONNECTING / PRECONNECTED
    conversation_state_t conversation # IDLE → WAKEUP_LISTENING → PLAYING_PROMPT
                                      #   → RECORDING → WAITING_RESPONSE
                                      #   → PLAYING_TTS → FOLLOWUP_WAITING
    bool preinit_done                 # 音频预初始化完成
    bool music_playing                # 音乐播放中
    bool ota_running                  # OTA 升级中
    bool error                        # 系统错误
}
```

### 4.2 状态转换规则

**WiFi 状态机：**
```
DISCONNECTED ──(wifi_manager_connect)──→ CONNECTING
CONNECTING ──(STA_CONNECTED)──→ CONNECTED（L2 已连接，无 IP）
CONNECTED ──(GOT_IP)──→ GOT_IP
任意状态 ──(STA_DISCONNECTED)──→ DISCONNECTED（自动重试 MAX_CONNECT_RETRY 次）
```

**对话状态机：**
```
IDLE ──(WAKEUP_LISTEN_REQUEST)──→ WAKEUP_LISTENING
WAKEUP_LISTENING ──(WAKEUP_DETECTED)──→ PLAYING_PROMPT
PLAYING_PROMPT ──(PROMPT_FINISHED / REALTIME_SPEECH_START)──→ RECORDING
RECORDING ──(REALTIME_SPEECH_STOP / WAITING_RESPONSE)──→ WAITING_RESPONSE
WAITING_RESPONSE ──(TTS_STARTED)──→ PLAYING_TTS
PLAYING_TTS ──(TTS_FINISHED)──→ FOLLOWUP_WAITING
FOLLOWUP_WAITING ──(CONVERSATION_TIMEOUT)──→ IDLE
FOLLOWUP_WAITING ──(WAKEUP_LISTEN_REQUEST)──→ WAKEUP_LISTENING（追问）
任意状态 ──(WIFI_DISCONNECTED / OMNI_DISCONNECTED)──→ IDLE
```

### 4.3 事件流

WiFi/TCP/MQTT/Omni 模块各自通过 `app_state_dispatch()` 直接通知状态变更。

瞬时事件（TCP 数据命令、消息到达等）通过 `system_event_group` 的事件位传递，由 `handle_worker_events()` 处理。

---

## 五、网络架构

### 5.1 双链路设计

```
                    ┌─── TCP Client ───→ 自定义业务服务器 (IP:port, NVS 持久化)
                    │     端口 8080, 自动重连, 空闲超时 10s
WiFi (STA) ────────┤
                    └─── MQTT Client ──→ OneNET 云平台
                          Token 鉴权 (HMAC-SHA256), 属性上报, 设备控制
```

两条链路完全独立，互不影响。WiFi 断开时两者同时回退。

### 5.2 TCP 模块

- **连接管理**：互斥锁保护 socket 状态，session_id 防止旧连接的关闭操作误杀新连接
- **接收任务**：`tcp_rx_task` 持续接收数据，通过回调 `tcp_data_handler()` 解析命令
- **命令协议**：纯文本命令（`hello`、`music`、`realtime`、`wakeup`、`ota_check`、`ota_start:<url>`、`ota_url:<url>`）
- **断线重连**：WiFi 就绪 + TCP 断开时自动重连，间隔 5 秒
- **NVS 持久化**：服务器 IP 保存在 NVS，重启后自动恢复

### 5.3 MQTT 模块

- **鉴权**：OneNET Token 生成（`access_key` Base64 解码 → HMAC-SHA256 签名 → Base64 编码 → URL 编码）
- **主题**：
  - 控制主题：`/ai_center/{product_id}/{device_name}/control`
  - 状态主题：`/ai_center/{product_id}/{device_name}/status`
  - OneNET 属性：`$sys/{product_id}/{device_name}/thing/property/post`
  - OneNET 属性设置：`$sys/{product_id}/{device_name}/thing/property/set`
- **自动订阅**：连接成功后自动订阅控制主题和属性主题
- **重连**：WiFi 就绪 + MQTT 断开 + 未启动时自动重连

---

## 六、音频子系统

### 6.1 麦克风模块（micro.c）

```
I2S 麦克风 (INMP441) ──→ micro_capture_task (优先级 7)
    │                      32bit 原始 → 16bit PCM
    │
    └──→ PCM 环形缓冲 (PSRAM, 64000 采样 ≈ 4 秒)
              │
              └──→ micro_read() ← 消费者（语音唤醒/实时识别/录音）
```

- **环形缓冲**：互斥锁 + 计数信号量实现生产者-消费者
- **VAD 引擎**：基于能量 / 过零率 / 峰值因子三维度判断语音起止
  - `VAD_VOICE_ENERGY_RATIO = 2`（语音能量 / 噪声底限的倍数）
  - `VAD_VOICE_START_DELAY_MS = 120`（语音开始确认延迟）
  - `VAD_SILENCE_TIMEOUT_MS = 1500`（静音超时，录音场景）
- **事件队列**：通知 app_state 语音开始 / 结束 / 录音完成

### 6.2 扬声器模块（speaker.c）

```
PCM 数据来源 ──→ g_speaker_queue (队列, 长度 24)
    │                 │
    │                 └──→ speaker_stream_task (优先级 6)
    │                          消费队列 → I2S 输出 (NUM_1)
    │
    ├── play_normal_pcm_file()    # SD 卡 PCM 文件播放
    ├── speaker_play_tone()       # 正弦波音调
    └── speaker_write_stream()    # 直接写入 PCM 数据
```

- **流式播放**：FreeRTOS 队列接收 PCM 节点，后台任务持续消费
- **动态采样率**：`speaker_reconfig_if_needed()` 按需重配 I2S
- **递归互斥锁**：保护 `audio_buffer`，支持嵌套调用（先写缓冲再调 write_stream）

### 6.3 音频管道总览

```
┌─────────────────────────────────────────────────────────────────┐
│                        语音对话完整流程                          │
├─────────────────────────────────────────────────────────────────┤
│                                                                 │
│  1. 唤醒阶段                                                    │
│     voice_wakeup_task                                           │
│       ├── AFE 音频前端 (AEC + NS + VAD)                         │
│       ├── WakeNet 唤醒词检测 (离线)                              │
│       └── 检测到唤醒词 → EVENT_VOICE_WAKEUP_DETECTED            │
│                                                                 │
│  2. 提示音                                                      │
│     wakeup_prompt_task                                          │
│       └── play_normal_pcm_file("gansha.pcm")                   │
│                                                                 │
│  3. 实时语音识别                                                 │
│     realtime_speech_task                                        │
│       ├── micro_read() → VAD 语音活动检测                       │
│       ├── 预语音缓存 (前 8 帧, 避免丢失语音开头)                │
│       ├── speech_omni_acquire_client() → 复用预连接             │
│       ├── speech_omni_send_audio_append()                       │
│       │     └── PCM → Base64 → WebSocket JSON                  │
│       └── 等待服务器响应完成                                     │
│                                                                 │
│  4. TTS 音频播放                                                │
│     omni_audio_decode_task                                      │
│       ├── WebSocket 回调 → Base64 音频 → 队列                   │
│       ├── Base64 解码 → PCM (PSRAM 分配)                       │
│       ├── 预缓冲 3 个包后开始播放                               │
│       └── speaker_stream_enqueue_take_buffer() → I2S 输出      │
│                                                                 │
│  5. 追问等待                                                    │
│     FOLLOWUP_WAITING 状态                                       │
│       ├── 用户再次说话 → 回到步骤 3                             │
│       └── 超时 → CONV_IDLE                                      │
│                                                                 │
└─────────────────────────────────────────────────────────────────┘
```

---

## 七、FreeRTOS 任务全景

### 7.1 任务列表

| 任务名 | 栈 | 优先级 | 核心 | 功能 |
|--------|------|--------|------|------|
| `ui_task` | 8K | 5 | 1 | LVGL UI 主循环 |
| `worker` | 10K | 5 | 0 | 系统核心状态机和事件循环 |
| `preinit` | 8K | 4 | 0 | 音频预初始化（一次性） |
| `wakeup_prompt` | 4K | 4 | 0 | 播放唤醒提示音（一次性） |
| `ota_task` | 12K | 5 | 0 | OTA 固件升级（一次性） |
| `tcp_rx` | 6K | 5 | 0 | TCP 数据接收（持续） |
| `micro_capture` | 4K | 7 | 0 | I2S 麦克风后台采集（持续） |
| `recording_task` | 10K | 5 | - | WAV 录音保存（一次性） |
| `speaker_stream_task` | 4K | 6 | 0 | 扬声器流播放（持续） |
| `audio_task` | 8K | 5 | 0 | PCM 文件播放（一次性） |
| `app_ui_cmd_worker` | 8K | 4 | 0 | UI 命令后台处理（持续） |
| `async_log` | 4K | 2 | - | 异步日志输出（持续） |
| `voice_wakeup` | 8K | 5 | 0 | WakeNet 唤醒词检测（持续） |
| `realtime_speech` | 12K | 5 | 0 | 实时 Omni 语音对话（一次性） |
| `omni_prepare_task` | 10K | 4 | 0 | Omni WebSocket 预连接（一次性） |
| `omni_audio_decode` | 6K | 5 | 0 | Omni TTS 音频解码（持续） |
| `mic_raw_monitor` | 8K | 6 | 0 | 麦克风原始数据监测（调试用） |

### 7.2 任务优先级设计

```
优先级 7: micro_capture        ← 最高，实时音频不能丢
优先级 6: speaker_stream_task  ← 高，音频播放要流畅
           mic_raw_monitor
优先级 5: worker               ← 核心状态机
           ui_task             ← UI 响应
           tcp_rx              ← 网络接收
           realtime_speech     ← 语音对话
           voice_wakeup        ← 唤醒检测
           omni_audio_decode   ← 音频解码
           audio_task           ← 文件播放
           ota_task
           recording_task
优先级 4: preinit              ← 初始化
           wakeup_prompt
           omni_prepare_task   ← 预连接（不阻塞主流程）
           app_ui_cmd_worker   ← UI 命令
优先级 2: async_log            ← 最低，日志不阻塞业务
```

### 7.3 核心分配

- **Core 0**：所有音频和网络任务（实时性要求高）
- **Core 1**：UI 任务（LVGL 渲染，与其他任务隔离）

---

## 八、同步原语总览

| 名称 | 类型 | 位置 | 用途 |
|------|------|------|------|
| `system_event_group` | EventGroup | main.c | 系统事件组，12 个事件位 |
| `s_lock` | Mutex | app_state.c | 状态结构体保护 |
| `tcp_client.lock` | Mutex | tcp.c | socket 状态保护 |
| `tcp_client.connect_lock` | Mutex | tcp.c | 防止并发连接 |
| `tcp_client.event_group` | EventGroup | tcp.c | RX 任务等待连接就绪 |
| `s_micro_mutex` | Mutex | micro.c | 麦克风生命周期保护 |
| `s_ring_mutex` | Mutex | micro.c | 环形缓冲读写保护 |
| `s_ring_data_sem` | CountingSem | micro.c | 环形缓冲可读采样计数 |
| `s_event_mutex` | Mutex | micro.c | 麦克风事件队列保护 |
| `s_audio_buf_mutex` | RecursiveMutex | speaker.c | 音频缓冲区保护 |
| `g_speaker_mutex` | Mutex | speaker.c | 扬声器初始化保护 |
| `g_speaker_queue` | Queue(24) | speaker.c | PCM 数据节点队列 |
| `g_omni_mutex` | Mutex | speech_omni.c | Omni 客户端保护 |
| `g_omni_audio_delta_queue` | Queue(16) | speech_audio.c | Omni 音频增量队列 |
| `s_app_ui_cmd_queue` | Queue(8) | app_ui_command.c | UI 命令队列 |
| `s_log_queue` | Queue(128) | async_log.c | 异步日志队列 |

---

## 九、硬件引脚分配

### 9.1 I2S 麦克风（I2S_NUM_0）

| 信号 | GPIO |
|------|------|
| WS | 38 |
| DIN | 40 |
| SCK | 39 |

### 9.2 I2S 扬声器（I2S_NUM_1）

| 信号 | GPIO |
|------|------|
| BCLK | 41 |
| LCLK | 2 |
| DATA | 42 |

### 9.3 LCD（SPI2_HOST）

| 信号 | GPIO |
|------|------|
| SCK | 15 |
| MOSI | 18 |
| RES | 8 |
| DC | 16 |
| CS | 17 |
| BLK | 9 |

屏幕：ST7789，240×280，SPI 时钟 40MHz

### 9.4 触摸屏（I2C）

| 信号 | GPIO |
|------|------|
| RST | 10 |
| INT | 11 |
| SDA | 12 |
| SCL | 13 |

芯片：CST816，I2C 地址 0x15

### 9.5 SD 卡（SDMMC 1-bit）

| 信号 | GPIO |
|------|------|
| CLK | 5 |
| CMD | 6 |
| D0 | 4 |

---

## 十、模块间调用关系

```
┌──────────────────────────────────────────────────────────────┐
│                        app_main (main.c)                     │
│  系统入口 → 创建事件组 → 创建 UI/Worker 任务                 │
└──────────┬───────────────────────────────────────────────────┘
           │
           ▼
┌──────────────────────────────────────────────────────────────┐
│                    app_state (app_state.c)                    │
│  状态中枢 ← 所有模块通过 dispatch() 报告状态变更             │
│  五维状态机：WiFi / TCP / MQTT / Omni / Conversation         │
└──────────┬───────────────────────────────────────────────────┘
           │
     ┌─────┼─────┬──────────┬──────────┬──────────┐
     ▼     ▼     ▼          ▼          ▼          ▼
  wifi.c  tcp.c  mqtt.c   speech_*   micro.c   speaker.c
     │     │      │          │          │          │
     │     │      │          │          │          │
     │     │      ├── crypto_utils.c   │          │
     │     │      └── nvs_utils.c      │          │
     │     │                           │          │
     │     └── nvs_utils.c             │          │
     │                                 │          │
     └─────────────────────────────────┼──────────┘
                                       │
                              speech_omni.c ──→ crypto_utils.c
                              speech_audio.c ──→ speaker.c + mem_utils.c
                              speech_realtime.c ──→ micro.c
                              speech_wakeup.c ──→ micro.c
```

### 10.1 通知路径

| 源模块 | 通知方式 | 目标 |
|--------|----------|------|
| wifi.c | `app_state_dispatch()` | app_state |
| mqtt.c | `app_state_dispatch()` | app_state |
| tcp.c | `xEventGroupSetBits()` → worker | app_state（间接） |
| speech_wakeup.c | `xEventGroupSetBits()` | worker 事件循环 |
| speech_realtime.c | `xEventGroupSetBits()` | worker 事件循环 |
| speaker.c | `xEventGroupSetBits()` | worker 事件循环 |

---

## 十一、内存策略

### 11.1 PSRAM 用途

| 用途 | 大小 | 说明 |
|------|------|------|
| LVGL 显示双缓冲 | 2 × 240×80×2 = 76.8KB | 避免撕裂 |
| PCM 环形缓冲 | 64000 × 2 = 125KB | 4 秒音频缓存 |
| Omni 音频解码缓冲 | 按需 | TTS PCM 数据 |
| LCD 填充缓存 | 512B | 区域填充用 |

### 11.2 统一释放（mem_utils.c）

`app_free()` 统一使用 `heap_caps_free()`，可安全释放 `malloc()` 和 `heap_caps_malloc()` 分配的内存，解决 PSRAM / 内部 RAM 分配不匹配问题。

---

## 十二、日志系统

### 12.1 异步日志架构

```
ESP_LOGI(tag, fmt, ...)                     # 原始宏
    │
    └── log_redirect.h 重定向为 ASYNC_LOGI  # header.h 末尾 include
              │
              └── async_log_write()         # 格式化 → 入队（非阻塞）
                        │
                        └── s_log_queue (128 条, 每条 256 字节)
                              │
                              └── async_log_task (优先级 2)
                                    └── esp_log_write() → UART 输出
```

- 队列满时丢弃并计数（每 100 条打印一次警告）
- `async_log_init()` 前的日志自动降级为同步输出

---

## 十三、UI 子系统

### 13.1 LVGL 移植

- **显示**：双缓冲 PSRAM，PARTIAL 渲染模式（80 行高），flush 回调通过 `LCD_PushColors` 推送
- **触摸**：CST816 读取坐标，支持镜像 / 交换 / 偏移映射
- **UI 框架**：LVGL Guider 生成的代码（`ui/generated/`），自定义逻辑在 `ui/custom/`

### 13.2 UI 命令处理

UI 按钮点击 → `app_ui_cmd_*()` → 队列 → `app_ui_cmd_worker_task` → 调用 tcp/mqtt 接口

避免 UI 线程阻塞网络操作。

---

## 十四、配置参数速查

### 14.1 网络配置

| 参数 | 值 | 位置 |
|------|------|------|
| WiFi SSID | `"yuan"` | header.h |
| WiFi 密码 | `"12345678"` | header.h |
| WiFi 最大重试 | 6 次 | header.h |
| TCP 服务器端口 | 8080 | header.h |
| TCP 接收超时 | 5000ms | header.h |
| TCP 重连间隔 | 5000ms | header.h |
| TCP 空闲超时 | 10s | tcp.c |
| OneNET MQTT URI | `mqtt://studio-mqtt.heclouds.com:1883` | mqtt.h |
| OneNET Product ID | `F9xo3K4rRE` | mqtt.h |

### 14.2 音频配置

| 参数 | 值 | 位置 |
|------|------|------|
| 麦克风采样率 | 16000 Hz | speech_internal.h |
| 扬声器采样率 | 24000 Hz | speech_internal.h |
| 每帧采样数 | 640（40ms） | speech_internal.h |
| 环形缓冲大小 | 64000 采样（4s） | micro.c |
| Omni 输出采样率 | 24000 Hz | speech_internal.h |
| Omni TTS 语音 | `"Dylan"` | speech_internal.h |
| 唤醒提示音 | `"/sdcard/gansha.pcm"` | main.c |

### 14.3 对话配置

| 参数 | 值 | 位置 |
|------|------|------|
| 首轮等待用户说话超时 | 8000ms | header.h |
| 追问等待用户说话超时 | 3000ms | header.h |
| 预缓冲包数 | 3 个 | speech_audio.c |
| 预语音缓存帧数 | 8 帧 | speech_realtime.c |
