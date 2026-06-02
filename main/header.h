#ifndef HEADER_H
#define HEADER_H

#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <ctype.h>
#include <time.h>
#include <math.h>
#include <sys/unistd.h>
#include <sys/stat.h>

#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_system.h"
#include "esp_vfs_fat.h"
#include "esp_https_ota.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"

#include "nvs.h"
#include "nvs_flash.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"

#include "lwip/err.h"
#include "lwip/sockets.h"
#include "lwip/sys.h"
#include "lwip/netdb.h"

#include "driver/gpio.h"
#include "driver/uart.h"
#include "driver/i2s_std.h"
#include "driver/i2s_common.h"
#include "driver/i2s_pdm.h"
#include "driver/sdmmc_host.h"

#include "sdmmc_cmd.h"
#include "cJSON.h"

#include "mbedtls/md.h"
#include "mbedtls/base64.h"

#include "esp_mn_models.h"
#include "model_path.h"
#include "esp_mn_iface.h"
#include "esp_wn_iface.h"
#include "esp_wn_models.h"
#include "esp_afe_sr_models.h"

#include "app_state.h"

/* 系统事件位 */
#define EVENT_WIFI_CONNECTED         BIT0
#define EVENT_TCP_CONNECTED          BIT1
#define EVENT_RECV_HELLO             BIT2
#define EVENT_RECV_NIHAO             BIT3
#define EVENT_RECORDING_DONE         BIT4
#define EVENT_DETECTION_DONE         BIT5
#define EVENT_TCP_DISCONNECTED       BIT6
#define EVENT_OTA_CHECK              BIT7
#define EVENT_OTA_START              BIT8
#define EVENT_RECV_MUSIC             BIT9
#define EVENT_PLAYING                BIT10
#define EVENT_RECV_REALTIME_SPEECH   BIT11
#define EVENT_RECV_VOICE_WAKEUP      BIT12
#define EVENT_VOICE_WAKEUP_DETECTED  BIT13
#define EVENT_TTS_FINISHED           BIT14
#define EVENT_CONVERSATION_TIMEOUT   BIT15
#define EVENT_MQTT_CONNECTED         BIT16
#define EVENT_MQTT_DISCONNECTED      BIT17
#define EVENT_MQTT_MESSAGE_RECEIVED  BIT18
#define EVENT_PREINIT_DONE           BIT19

/* 硬件与音频配置 */
#define I2S_PORT                0
#define MIC_WS                  (GPIO_NUM_38)
#define MIC_DIN                 (GPIO_NUM_40)
#define MIC_SCK                 (GPIO_NUM_39)
#define sound_rate              16000
#define TimeOut_ms              100
#define AUDIO_BUFFER_SIZE       960
#define DETECTION_BUFFER_SIZE   256
#define DETECTION_INTERVAL_MS   50
#define VAD_THRESHOLD           1000000

/* SD 卡 */
#define MAX_CHAR_SIZE           64
#define MOUNT_POINT             "/sdcard"

/* TCP */
#define TCP_RECV_BUFFER_SIZE    1024
#define TCP_SEND_TIMEOUT        5000
#define TCP_RECV_TIMEOUT        5000
#define TCP_RECONNECT_DELAY_MS  5000
#define TCP_SERVER_PORT         8080

/* WiFi */
#define MAX_CONNECT_RETRY       6
#define DEFAULT_WIFI_SSID       "yuan"
#define DEFAULT_WIFI_PASSWORD   "12345678"

/* MQTT */
#define MQTT_BROKER_URL         "mqtt://192.168.1.100:1883"
#define MQTT_CLIENT_ID          "esp32_device"
#define MQTT_USERNAME           ""
#define MQTT_PASSWORD           ""
#define MQTT_TOPIC_SUBSCRIBE    "esp32/commands"
#define MQTT_TOPIC_PUBLISH      "esp32/status"
#define MQTT_TOPIC_CONTROL      "esp32/control"

/* OneNET */
#define ONENET_PRODUCT_ID       "F9xo3K4rRE"
#define ONENET_DEVICE_NAME      "esp32-hwh"
#define ONENET_ACCESS_KEY       "JxmpuQ8DucVrEbnfC21TiwVzBcd1CdW3KXdbHwGTrbU="
#define ONENET_MQTT_URI         "mqtt://studio-mqtt.heclouds.com:1883"

/* 对话相关 */
#define FIRST_TURN_WAIT_USER_SPEAK_TIMEOUT_MS 8000
#define NEXT_TURN_WAIT_USER_SPEAK_TIMEOUT_MS  3000

extern char ota_firmware_url[512];
extern EventGroupHandle_t system_event_group;

/*
 * 异步日志重定向：将 ESP_LOGI/W/E 统一走异步队列。
 * 必须放在最后，覆盖前面 esp_log.h 中的原始宏定义。
 * async_log_write 内部有降级逻辑——async_log_init() 之前
 * 的日志自动走同步输出，不会丢失。
 */
#include "log_redirect.h"

#endif