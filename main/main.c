#include "header.h"
#include "wifi.h"
#include "tcp.h"
#include "micro.h"
#include "sd.h"
#include "speaker.h"
#include "ota.h"
#include "lcd.h"
#include "lcd_init.h"
#include "speech_recognition.h"
#include "mqtt.h"
#include "app_state.h"

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"

#include "lvgl.h"
#include "lvgl_port.h"
#include "touch.h"
#include "gui_guider.h"
#include "events_init.h"
#include "custom.h"

#define TAG "APP"

lv_ui guider_ui;
char ota_firmware_url[512] = {0};
EventGroupHandle_t system_event_group = NULL;

static TaskHandle_t g_system_preinit_task_handle = NULL;
static TaskHandle_t g_app_worker_task_handle = NULL;
static TaskHandle_t g_ui_task_handle = NULL;
static TaskHandle_t g_wakeup_prompt_task_handle = NULL;

static bool g_system_preinit_started = false;
static bool g_omni_preconnect_started = false;
static bool g_network_services_started = false;

/*
 * 这里把网络事件也加入 worker mask。
 * 网络状态统一交给 app_state_dispatch() 处理。
 */
#define APP_WORKER_EVENT_MASK (                     \
    EVENT_TCP_CONNECTED |                           \
    EVENT_TCP_DISCONNECTED |                        \
    EVENT_PREINIT_DONE |                            \
    EVENT_RECV_MUSIC |                              \
    EVENT_RECV_REALTIME_SPEECH |                    \
    EVENT_RECV_VOICE_WAKEUP |                       \
    EVENT_VOICE_WAKEUP_DETECTED |                   \
    EVENT_TTS_FINISHED |                            \
    EVENT_CONVERSATION_TIMEOUT |                    \
    EVENT_OTA_CHECK |                               \
    EVENT_OTA_START |                               \
    EVENT_MQTT_MESSAGE_RECEIVED                     \
)

static bool app_conversation_is(conversation_state_t expected)
{
    app_state_t state;
    app_state_snapshot(&state);
    return state.conversation == expected;
}

static bool app_tcp_is_connected(void)
{
    return app_state_is_tcp_connected();
}

static bool app_wifi_is_ready(void)
{
    return app_state_is_wifi_ready();
}

static void system_preinit_task(void *pvParameters)
{
    (void)pvParameters;

    ESP_LOGI(TAG, "Audio preinit start");

    micro_init();
    speaker_start_stream_task(24000);

    app_state_dispatch(APP_EVT_PREINIT_DONE);

    if (system_event_group != NULL) {
        xEventGroupSetBits(system_event_group, EVENT_PREINIT_DONE);
    }

    ESP_LOGI(TAG, "Audio preinit done");

    g_system_preinit_task_handle = NULL;
    vTaskDelete(NULL);
}

static void start_system_preinit(void)
{
    if (g_system_preinit_started) {
        return;
    }

    g_system_preinit_started = true;

    /*
     * 原来是 12288。
     * 这里降到 6144，减少 internal RAM 压力。
     */
    xTaskCreatePinnedToCore(system_preinit_task,
                            "preinit",
                            8192,
                            NULL,
                            4,
                            &g_system_preinit_task_handle,
                            0);
}

static void start_omni_preconnect(void)
{
    if (g_omni_preconnect_started) {
        return;
    }

    if (!app_state_is_preinit_done()) {
        return;
    }

    if (esp_get_free_heap_size() < 80 * 1024) {
        ESP_LOGW(TAG, "Heap low, delay Omni preconnect");
        return;
    }

    g_omni_preconnect_started = true;

    app_state_dispatch(APP_EVT_OMNI_PRECONNECTING);

    speech_omni_prepare_connection_async();

    /*
     * speech_omni_prepare_connection_async() 是异步函数。
     * 这里不能立刻认为已经连接完成。
     * 真正完成由 handle_system_state_logic() 轮询 speech_omni_is_preconnected()。
     */
}

static void mqtt_connect_once(void)
{
    /*
     * mqtt_client_connect() 内部已处理：
     * - WiFi 未就绪检查
     * - client 未初始化时自动 init
     * - 已连接/已启动时跳过
     * - app_state_dispatch(APP_EVT_MQTT_CONNECTING)
     *
     * 这里只需做一层快速短路，避免频繁进入函数体。
     */
    if (mqtt_client_get_state() != MQTT_STATE_IDLE) {
        return;
    }

    mqtt_client_connect();
}

static void start_network_services_once(void)
{
    if (g_network_services_started) {
        return;
    }

    if (!app_wifi_is_ready()) {
        return;
    }

    g_network_services_started = true;

    ESP_LOGI(TAG, "Start network services: TCP and MQTT init");

    /*
     * TCP 只初始化一次。
     * 断线重连时不要重复 tcp_client_init()。
     */
    app_state_dispatch(APP_EVT_TCP_CONNECTING);
    tcp_client_init(tcp_state_handler, tcp_data_handler);
    tcp_server_ip_load_from_nvs();
    try_connect_to_server();

    /*
     * MQTT 只 init 一次。
     *
     * 关键修改：
     * MQTT 不再依赖业务 TCP 是否连接。
     * OneNET MQTT 和你自己的 TCP 服务器是两条不同链路。
     * 只要 WiFi 已经 GOT_IP，就可以启动 MQTT。
     */
    mqtt_connect_once();
}

static void wakeup_prompt_task(void *pvParameters)
{
    (void)pvParameters;

    const char *wakeup_pcm_file = MOUNT_POINT "/gansha.pcm";

    play_normal_pcm_file(wakeup_pcm_file);

    vTaskDelay(pdMS_TO_TICKS(80));

    app_state_dispatch(APP_EVT_PROMPT_FINISHED);

    if (system_event_group != NULL) {
        xEventGroupSetBits(system_event_group, EVENT_RECV_REALTIME_SPEECH);
    }

    g_wakeup_prompt_task_handle = NULL;
    vTaskDelete(NULL);
}

static void start_wakeup_prompt_task(void)
{
    if (g_wakeup_prompt_task_handle != NULL) {
        return;
    }

    /*
     * 原来是 8192。
     * 播放提示音任务逻辑较轻，4096 更合适。
     */
    xTaskCreatePinnedToCore(wakeup_prompt_task,
                            "wakeup_prompt",
                            4096,
                            NULL,
                            4,
                            &g_wakeup_prompt_task_handle,
                            0);
}

static void handle_worker_events(EventBits_t bits)
{
    /*
     * 关键修正：
     * 如果同一轮同时收到 TCP_CONNECTED 和 TCP_DISCONNECTED，
     * 说明大概率是旧连接失败留下的断开事件 + fallback 成功后的连接事件。
     *
     * 这种情况下必须让 CONNECTED 获胜。
     * 否则 app_state 会被旧的 DISCONNECTED 覆盖。
     */
    if ((bits & EVENT_TCP_CONNECTED) && (bits & EVENT_TCP_DISCONNECTED)) {
        ESP_LOGW(TAG, "TCP connected and disconnected events in same batch, prefer CONNECTED");
        bits &= ~EVENT_TCP_DISCONNECTED;
    }

    /*
     * WiFi 状态变更已由 wifi.c 直接 dispatch 到 app_state，
     * 不再通过 system_event_group 中转，无需处理 EVENT_WIFI_CONNECTED。
     */

    /*
     * 先处理 TCP_DISCONNECTED，再处理 TCP_CONNECTED。
     * 即使以后同批事件没有被上面的逻辑过滤，最终也以 CONNECTED 为准。
     */
    if (bits & EVENT_TCP_DISCONNECTED) {
        app_state_dispatch(APP_EVT_TCP_DISCONNECTED);

        /*
         * TCP 断开只影响业务 TCP。
         *
         * 不要重置 g_network_services_started。
         * 不要把 MQTT 状态跟着 TCP 一起拉下来。
         *
         * TCP 后续重连交给 handle_system_state_logic()。
         */
    }

    if (bits & EVENT_TCP_CONNECTED) {
        app_state_dispatch(APP_EVT_TCP_CONNECTED);
    }

    /*
     * MQTT 状态变更已由 mqtt.c 直接 dispatch 到 app_state，
     * 不再通过 system_event_group 中转，无需处理 CONNECTED/DISCONNECTED。
     * EVENT_MQTT_MESSAGE_RECEIVED（瞬时事件）仍通过 event_group 传递。
     */

    if (bits & EVENT_PREINIT_DONE) {
        app_state_dispatch(APP_EVT_PREINIT_DONE);
    }

    if (bits & EVENT_RECV_MUSIC) {
        app_state_dispatch(APP_EVT_MUSIC_STARTED);

        const char *music_file = MOUNT_POINT "/music.pcm";
        play_normal_pcm_file(music_file);

        app_state_dispatch(APP_EVT_MUSIC_STOPPED);
    }

    /*
     * EVENT_RECV_VOICE_WAKEUP：
     * 这里按原来的语义保留为“请求启动唤醒监听”。
     */
    if (bits & EVENT_RECV_VOICE_WAKEUP) {
        app_state_dispatch(APP_EVT_WAKEUP_LISTEN_REQUEST);

        if (app_conversation_is(CONV_WAKEUP_LISTENING)) {
            start_voice_wakeup_task();
        }
    }

    /*
     * EVENT_VOICE_WAKEUP_DETECTED：
     * 真正检测到唤醒词后，先播放提示音，再启动实时语音识别。
     */
    if (bits & EVENT_VOICE_WAKEUP_DETECTED) {
        app_state_dispatch(APP_EVT_WAKEUP_DETECTED);

        if (app_conversation_is(CONV_PLAYING_PROMPT)) {
            start_wakeup_prompt_task();
        }
    }

    /*
     * 提示音任务会投递 EVENT_RECV_REALTIME_SPEECH。
     * 这里进入录音状态，并启动实时语音任务。
     */
    if (bits & EVENT_RECV_REALTIME_SPEECH) {
        app_state_dispatch(APP_EVT_REALTIME_SPEECH_START);

        if (app_conversation_is(CONV_RECORDING)) {
            start_realtime_speech_recognition_task();
        }
    }

    if (bits & EVENT_TTS_FINISHED) {
        app_state_dispatch(APP_EVT_TTS_FINISHED);

        /*
         * TTS 完成后进入 FOLLOWUP_WAITING。
         * 如果你希望它直接回到唤醒监听，可以改为：
         *
         * app_state_dispatch(APP_EVT_CONVERSATION_TIMEOUT);
         */
    }

    if (bits & EVENT_CONVERSATION_TIMEOUT) {
        app_state_dispatch(APP_EVT_CONVERSATION_TIMEOUT);
    }

    if (bits & EVENT_OTA_CHECK) {
        const char *ver = ota_get_current_version();

        ESP_LOGI(TAG, "OTA check, version=%s", ver ? ver : "unknown");

        if (app_tcp_is_connected()) {
            tcp_client_send_string("ota_version:%s", ver ? ver : "unknown");
        }
    }

    if (bits & EVENT_OTA_START) {
        if (ota_firmware_url[0] != '\0') {
            app_state_dispatch(APP_EVT_OTA_STARTED);

            char *url = strdup(ota_firmware_url);
            if (url != NULL) {
                xTaskCreatePinnedToCore(ota_task,
                                        "ota_task",
                                        12288,
                                        url,
                                        5,
                                        NULL,
                                        0);
            } else {
                ESP_LOGE(TAG, "strdup ota_firmware_url failed");
                app_state_dispatch(APP_EVT_ERROR);
            }
        }
    }

    if (bits & EVENT_MQTT_MESSAGE_RECEIVED) {
        ESP_LOGI(TAG, "MQTT message event");
    }
}

static void handle_system_state_logic(void)
{
    app_state_t state;

    /*
     * WiFi OK 后启动 TCP 和 MQTT 初始化。
     * 只允许执行一次。
     */
    start_network_services_once();

    /*
     * 读取当前状态快照。
     * 注意：不要长期持有 app_state_get() 返回指针。
     */
    app_state_snapshot(&state);

    /*
     * TCP 断开重连。
     *
     * 第一次启动交给 start_network_services_once()。
     * 后续断线才交给这里 try_connect_to_server()。
     */
    if (state.wifi == WIFI_GOT_IP &&
        state.tcp == TCP_DISCONNECTED &&
        g_network_services_started) {
        app_state_dispatch(APP_EVT_TCP_CONNECTING);
        try_connect_to_server();
    }

    /*
     * MQTT 重连逻辑。
     *
     * MQTT 不再依赖 state.tcp == TCP_CONNECTED。
     * 只要 WiFi 已经 GOT_IP，就可以连接 MQTT。
     *
     * mqtt_client_get_state() 读取 mqtt.c 内部状态机，
     * 比 app_state 更新更及时。
     */
    if (state.wifi == WIFI_GOT_IP &&
        state.mqtt == MQTT_DISCONNECTED &&
        mqtt_client_get_state() == MQTT_STATE_IDLE) {
        mqtt_connect_once();
    }

    /*
     * 音频预初始化完成 + MQTT 连接完成后，再启动 Omni 预连接。
     *
     * mqtt_client_get_state() 读取 mqtt.c 内部状态机，
     * 比 app_state 更新更及时，可避免 Omni 预连接被卡死。
     */
    if (state.preinit_done &&
        (state.mqtt == MQTT_CONNECTED || mqtt_client_get_state() == MQTT_STATE_CONNECTED) &&
        state.omni == OMNI_NOT_READY &&
        !g_omni_preconnect_started) {
        start_omni_preconnect();
    }

    /*
     * Omni 预连接异步完成检测。
     */
    if (state.omni == OMNI_PRECONNECTING) {
        if (speech_omni_is_preconnected()) {
            app_state_dispatch(APP_EVT_OMNI_PRECONNECTED);

            /*
             * 预连接成功后启动唤醒监听。
             */
            if (app_conversation_is(CONV_WAKEUP_LISTENING)) {
                start_voice_wakeup_task();
            }
        }
    }

    /*
     * 如果系统已经空闲但 Omni 已经预连接，则保持唤醒监听。
     */
    if (state.omni == OMNI_PRECONNECTED &&
        state.conversation == CONV_IDLE) {
        app_state_dispatch(APP_EVT_WAKEUP_LISTEN_REQUEST);

        if (app_conversation_is(CONV_WAKEUP_LISTENING)) {
            start_voice_wakeup_task();
        }
    }
}

static void app_worker_task(void *pvParameters)
{
    (void)pvParameters;

    ESP_LOGI(TAG, "app_worker_task started");

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
        ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "nvs_flash_init failed: %s", esp_err_to_name(ret));
        app_state_dispatch(APP_EVT_ERROR);
        ESP_LOGE(TAG, "NVS init failed, aborting app_worker_task");
        return;
    }

    init_sd_card();

    app_state_init();
    app_state_dispatch(APP_EVT_START);

    wifi_manager_init();
    wifi_manager_connect(DEFAULT_WIFI_SSID, DEFAULT_WIFI_PASSWORD);

    start_system_preinit();

    while (1) {
        EventBits_t bits = xEventGroupWaitBits(system_event_group,
                                               APP_WORKER_EVENT_MASK,
                                               pdTRUE,
                                               pdFALSE,
                                               pdMS_TO_TICKS(200));

        if (bits != 0) {
            handle_worker_events(bits);
        }

        handle_system_state_logic();

        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

static void ui_task(void *arg)
{
    (void)arg;

    lv_init();
    lv_port_display_init();
    lv_port_touch_init();

    setup_ui(&guider_ui);
    custom_init(&guider_ui);

    while (1) {
        lv_tick_inc(10);
        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void app_main(void)
{
    /*
     * 异步日志必须在所有任务创建之前初始化。
     * 初始化前的 ESP_LOGI 会自动降级为同步输出。
     */
    async_log_init();

    ESP_LOGI(TAG, "Application start");

    system_event_group = xEventGroupCreate();
    if (system_event_group == NULL) {
        ESP_LOGE(TAG, "Create event group failed");
        return;
    }

    LCD_Init();

    /*
     * 原来 ui_task 是 12288。
     * 先降到 8192，减少 internal RAM 占用。
     * 如果后续 LVGL 页面复杂导致栈不够，再调回 10240。
     */
    xTaskCreatePinnedToCore(ui_task,
                            "ui_task",
                            8192,
                            NULL,
                            5,
                            &g_ui_task_handle,
                            1);

    /*
     * 原来 worker 是 16384。
     * worker 主要做状态机和事件调度，10240 更合适。
     */
    xTaskCreatePinnedToCore(app_worker_task,
                            "worker",
                            10240,
                            NULL,
                            5,
                            &g_app_worker_task_handle,
                            0);

    ESP_LOGI(TAG, "Tasks created");
}