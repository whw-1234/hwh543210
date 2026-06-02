#include "tcp.h"

#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>

#include "esp_log.h"
#include "lwip/inet.h"

#define DEFAULT_TCP_SERVER_IP "100.99.120.17"

#define TCP_CONNECTED_BIT      BIT0
#define TCP_STOP_BIT           BIT1

#define TCP_IDLE_TIMEOUT_SEC   10   // 10秒无数据则主动断开

char g_tcp_server_ip[16] = DEFAULT_TCP_SERVER_IP;
static const char *TAG = "TCP";

typedef struct {
    int socket_fd;
    char server_ip[16];
    int server_port;
    char local_ip[16];

    TCP_STATE state;

    TaskHandle_t task_handle;
    EventGroupHandle_t event_group;
    SemaphoreHandle_t lock;
    SemaphoreHandle_t connect_lock;   // 新增：防止并发连接

    p_tcp_state_callback state_callback;
    p_tcp_data_callback data_callback;

    bool running;
    bool initialized;
    uint32_t session_id;

    TickType_t last_rx_tick;
} tcp_client_t;

static tcp_client_t tcp_client = {
    .socket_fd = -1,
    .server_port = TCP_SERVER_PORT,
    .state = TCP_STATE_DISCONNECTED,
    .task_handle = NULL,
    .event_group = NULL,
    .lock = NULL,
    .connect_lock = NULL,
    .state_callback = NULL,
    .data_callback = NULL,
    .running = false,
    .initialized = false,
    .session_id = 0,
    .last_rx_tick = 0
};

static void tcp_lock(void) {
    if (tcp_client.lock) xSemaphoreTake(tcp_client.lock, portMAX_DELAY);
}
static void tcp_unlock(void) {
    if (tcp_client.lock) xSemaphoreGive(tcp_client.lock);
}
static void tcp_connect_lock(void) {
    if (tcp_client.connect_lock) xSemaphoreTake(tcp_client.connect_lock, portMAX_DELAY);
}
static void tcp_connect_unlock(void) {
    if (tcp_client.connect_lock) xSemaphoreGive(tcp_client.connect_lock);
}

static const char *tcp_state_name(TCP_STATE state) {
    switch (state) {
        case TCP_STATE_DISCONNECTED: return "DISCONNECTED";
        case TCP_STATE_CONNECTING:   return "CONNECTING";
        case TCP_STATE_CONNECTED:    return "CONNECTED";
        case TCP_STATE_ERROR:        return "ERROR";
        default: return "UNKNOWN";
    }
}

static void tcp_update_state(TCP_STATE new_state) {
    p_tcp_state_callback cb = NULL;
    bool changed = false;
    tcp_lock();
    if (tcp_client.state != new_state) {
        tcp_client.state = new_state;
        cb = tcp_client.state_callback;
        changed = true;
    }
    tcp_unlock();
    if (changed) {
        ESP_LOGI(TAG, "state -> %s", tcp_state_name(new_state));
        if (cb) cb(new_state);
    }
}

static void tcp_close_socket_only(void) {
    int fd = -1;
    tcp_lock();
    if (tcp_client.socket_fd >= 0) {
        fd = tcp_client.socket_fd;
        tcp_client.socket_fd = -1;
        tcp_client.session_id++;
    }
    tcp_unlock();
    if (fd >= 0) {
        shutdown(fd, SHUT_RDWR);
        close(fd);
        ESP_LOGI(TAG, "closed socket fd=%d", fd);
    }
}

static bool tcp_close_socket_if_match(int fd, uint32_t session_id) {
    bool matched = false;
    tcp_lock();
    if (tcp_client.socket_fd == fd && tcp_client.session_id == session_id) {
        tcp_client.socket_fd = -1;
        tcp_client.session_id++;
        matched = true;
    }
    tcp_unlock();
    if (matched && fd >= 0) {
        shutdown(fd, SHUT_RDWR);
        close(fd);
        ESP_LOGI(TAG, "closed socket fd=%d (matched)", fd);
    }
    return matched;
}

static void tcp_force_disconnect(void) {
    ESP_LOGW(TAG, "force disconnect");
    tcp_close_socket_only();
    tcp_update_state(TCP_STATE_DISCONNECTED);
}

static bool tcp_is_socket_alive(int fd) {
    if (fd < 0) return false;
    int error = 0;
    socklen_t len = sizeof(error);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) != 0) return false;
    if (error != 0) {
        ESP_LOGW(TAG, "socket error: %d", error);
        return false;
    }
    return true;
}

static void tcp_rx_task(void *arg) {
    char rx_buffer[TCP_RECV_BUFFER_SIZE];
    (void)arg;
    ESP_LOGI(TAG, "rx task started");

    while (tcp_client.running) {
        EventBits_t bits = xEventGroupWaitBits(tcp_client.event_group,
                                               TCP_CONNECTED_BIT | TCP_STOP_BIT,
                                               pdTRUE, pdFALSE, portMAX_DELAY);
        if (bits & TCP_STOP_BIT) break;
        if (!(bits & TCP_CONNECTED_BIT)) continue;

        int fd;
        uint32_t my_session;
        char remote_ip[16];
        int remote_port;
        tcp_lock();
        fd = tcp_client.socket_fd;
        my_session = tcp_client.session_id;
        strncpy(remote_ip, tcp_client.server_ip, sizeof(remote_ip)-1);
        remote_ip[sizeof(remote_ip)-1] = '\0';
        remote_port = tcp_client.server_port;
        tcp_unlock();

        if (fd < 0) continue;

        ESP_LOGI(TAG, "rx loop started, remote=%s:%d, session=%lu",
                 remote_ip, remote_port, (unsigned long)my_session);

        // 初始延迟，避免立即返回 EAGAIN 导致误判
        vTaskDelay(pdMS_TO_TICKS(200));

        tcp_client.last_rx_tick = xTaskGetTickCount();

        while (tcp_client.running) {
            int current_fd;
            uint32_t current_session;
            tcp_lock();
            current_fd = tcp_client.socket_fd;
            current_session = tcp_client.session_id;
            tcp_unlock();

            if (current_fd != fd || current_session != my_session) {
                ESP_LOGW(TAG, "old rx loop exit, fd=%d cur_fd=%d session=%lu cur_sess=%lu",
                         fd, current_fd, (unsigned long)my_session, (unsigned long)current_session);
                tcp_update_state(TCP_STATE_DISCONNECTED);
                break;
            }

            TickType_t now = xTaskGetTickCount();

            #if TCP_IDLE_TIMEOUT_SEC > 0
            if ((now - tcp_client.last_rx_tick) > pdMS_TO_TICKS(TCP_IDLE_TIMEOUT_SEC * 1000)) {
                ESP_LOGW(TAG, "idle timeout, force disconnect");
                break;
            }
            #endif
            struct timeval tv = { .tv_sec = 0, .tv_usec = 500000 };
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

            int len = recv(fd, rx_buffer, sizeof(rx_buffer)-1, 0);
            if (len > 0) {
                tcp_client.last_rx_tick = now;
                rx_buffer[len] = '\0';
                if (tcp_client.data_callback) tcp_client.data_callback(rx_buffer, len);
                continue;
            } else if (len == 0) {
                ESP_LOGW(TAG, "server closed connection");
                break;
            } else {
                int err = errno;
                if (err == EAGAIN || err == EWOULDBLOCK || err == EINTR) continue;
                ESP_LOGE(TAG, "recv failed, errno=%d", err);
                break;
            }
        }

        if (tcp_close_socket_if_match(fd, my_session)) {
            tcp_update_state(TCP_STATE_DISCONNECTED);
        } else {
            ESP_LOGW(TAG, "ignore disconnect from stale rx loop");
        }
    }

    tcp_close_socket_only();
    tcp_update_state(TCP_STATE_DISCONNECTED);
    ESP_LOGW(TAG, "rx task ended");
    tcp_lock();
    tcp_client.task_handle = NULL;
    tcp_unlock();
    vTaskDelete(NULL);
}

void tcp_client_init(p_tcp_state_callback state_cb, p_tcp_data_callback data_cb) {
    if (tcp_client.lock == NULL) tcp_client.lock = xSemaphoreCreateMutex();
    if (tcp_client.connect_lock == NULL) tcp_client.connect_lock = xSemaphoreCreateMutex();
    if (tcp_client.event_group == NULL) tcp_client.event_group = xEventGroupCreate();

    tcp_lock();
    tcp_client.state_callback = state_cb;
    tcp_client.data_callback = data_cb;
    tcp_client.running = true;
    bool already = tcp_client.initialized;
    tcp_client.initialized = true;
    if (tcp_client.socket_fd < 0) tcp_client.socket_fd = -1;
    tcp_unlock();

    if (!already) {
        if (!tcp_server_ip_load_from_nvs()) {
            strncpy(g_tcp_server_ip, DEFAULT_TCP_SERVER_IP, sizeof(g_tcp_server_ip)-1);
            g_tcp_server_ip[sizeof(g_tcp_server_ip)-1] = '\0';
        }
        tcp_lock();
        strncpy(tcp_client.server_ip, g_tcp_server_ip, sizeof(tcp_client.server_ip)-1);
        tcp_client.server_ip[sizeof(tcp_client.server_ip)-1] = '\0';
        tcp_client.server_port = TCP_SERVER_PORT;
        tcp_unlock();
    }

    if (tcp_client.task_handle == NULL) {
        if (xTaskCreatePinnedToCore(tcp_rx_task, "tcp_rx", 6144, NULL, 5,
                                    &tcp_client.task_handle, 0) != pdPASS) {
            ESP_LOGE(TAG, "create tcp_rx task failed");
            tcp_update_state(TCP_STATE_ERROR);
            return;
        }
    }
    if (!already) tcp_update_state(TCP_STATE_DISCONNECTED);
    ESP_LOGI(TAG, "client init done, server=%s:%d", tcp_client.server_ip, tcp_client.server_port);
}

void tcp_client_deinit(void) {
    tcp_lock();
    tcp_client.running = false;
    tcp_client.initialized = false;
    tcp_unlock();
    if (tcp_client.event_group) xEventGroupSetBits(tcp_client.event_group, TCP_STOP_BIT);
    tcp_close_socket_only();
}

bool tcp_client_connect(const char *server_ip, int port) {
    // 防重入
    if (!tcp_client.connect_lock) tcp_client.connect_lock = xSemaphoreCreateMutex();
    if (!tcp_client.connect_lock) return false;
    if (xSemaphoreTake(tcp_client.connect_lock, pdMS_TO_TICKS(5000)) != pdTRUE) {
        ESP_LOGE(TAG, "connect already in progress");
        return false;
    }

    bool success = false;
    do {
        if (server_ip == NULL || server_ip[0] == '\0' || port <= 0) {
            ESP_LOGE(TAG, "invalid server address");
            break;
        }

        tcp_lock();
        // 强制修复残留状态
        if (tcp_client.state == TCP_STATE_CONNECTED || tcp_client.state == TCP_STATE_CONNECTING) {
            ESP_LOGW(TAG, "state %s before connect, force disconnect", tcp_state_name(tcp_client.state));
            tcp_unlock();
            tcp_force_disconnect();
            tcp_lock();
        }
        tcp_unlock();

        tcp_update_state(TCP_STATE_CONNECTING);
        tcp_close_socket_only();

        int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
        if (fd < 0) {
            ESP_LOGE(TAG, "socket create failed, errno=%d", errno);
            tcp_update_state(TCP_STATE_ERROR);
            tcp_update_state(TCP_STATE_DISCONNECTED);
            break;
        }

        struct timeval send_timeout = { .tv_sec = TCP_SEND_TIMEOUT/1000, .tv_usec = (TCP_SEND_TIMEOUT%1000)*1000 };
        struct timeval recv_timeout = { .tv_sec = TCP_RECV_TIMEOUT/1000, .tv_usec = (TCP_RECV_TIMEOUT%1000)*1000 };
        if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout)) != 0) {
            ESP_LOGW(TAG, "setsockopt SO_SNDTIMEO failed, errno=%d", errno);
        }
        if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &recv_timeout, sizeof(recv_timeout)) != 0) {
            ESP_LOGW(TAG, "setsockopt SO_RCVTIMEO failed, errno=%d", errno);
        }

        struct sockaddr_in dest_addr = {0};
        dest_addr.sin_family = AF_INET;
        dest_addr.sin_port = htons(port);
        if (inet_pton(AF_INET, server_ip, &dest_addr.sin_addr) != 1) {
            ESP_LOGE(TAG, "invalid IPv4 address: %s", server_ip);
            close(fd);
            tcp_update_state(TCP_STATE_ERROR);
            tcp_update_state(TCP_STATE_DISCONNECTED);
            break;
        }

        ESP_LOGI(TAG, "connecting to %s:%d", server_ip, port);
        if (connect(fd, (struct sockaddr*)&dest_addr, sizeof(dest_addr)) != 0) {
            ESP_LOGE(TAG, "connect failed, errno=%d", errno);
            close(fd);
            tcp_update_state(TCP_STATE_ERROR);
            tcp_update_state(TCP_STATE_DISCONNECTED);
            break;
        }

        struct sockaddr_in local_addr;
        socklen_t addr_len = sizeof(local_addr);
        if (getsockname(fd, (struct sockaddr*)&local_addr, &addr_len) == 0) {
            inet_ntop(AF_INET, &local_addr.sin_addr, tcp_client.local_ip, sizeof(tcp_client.local_ip));
        } else {
            tcp_client.local_ip[0] = '\0';
        }

        tcp_lock();
        tcp_client.socket_fd = fd;
        tcp_client.session_id++;
        strncpy(tcp_client.server_ip, server_ip, sizeof(tcp_client.server_ip)-1);
        tcp_client.server_ip[sizeof(tcp_client.server_ip)-1] = '\0';
        tcp_client.server_port = port;
        strncpy(g_tcp_server_ip, server_ip, sizeof(g_tcp_server_ip)-1);
        g_tcp_server_ip[sizeof(g_tcp_server_ip)-1] = '\0';
        tcp_unlock();

        ESP_LOGI(TAG, "connected, local_ip=%s", tcp_client.local_ip);
        tcp_update_state(TCP_STATE_CONNECTED);

        // 确保事件组中的连接位被设置（可能因为之前残留而被清除）
        if (tcp_client.event_group) {
            xEventGroupClearBits(tcp_client.event_group, TCP_CONNECTED_BIT);
            xEventGroupSetBits(tcp_client.event_group, TCP_CONNECTED_BIT);
        }
        success = true;
    } while (0);

    tcp_connect_unlock();
    return success;
}

// ==================== 修改后的函数 ====================
void try_connect_to_server(void) {
    char ip[16];
    TCP_STATE state;
    tcp_lock();
    state = tcp_client.state;
    strncpy(ip, tcp_client.server_ip, sizeof(ip)-1);
    ip[sizeof(ip)-1] = '\0';
    tcp_unlock();

    if (state == TCP_STATE_CONNECTED && !tcp_client_is_connected()) {
        ESP_LOGW(TAG, "state CONNECTED but socket dead, forcing disconnect");
        tcp_force_disconnect();
        state = TCP_STATE_DISCONNECTED;
    }
    if (state == TCP_STATE_CONNECTING || state == TCP_STATE_CONNECTED) {
        ESP_LOGW(TAG, "skip connect, current state=%s", tcp_state_name(state));
        return;
    }
    if (ip[0] == '\0') {
        strncpy(ip, g_tcp_server_ip, sizeof(ip)-1);
        ip[sizeof(ip)-1] = '\0';
    }
    if (ip[0] == '\0') {
        strncpy(ip, DEFAULT_TCP_SERVER_IP, sizeof(ip)-1);
        ip[sizeof(ip)-1] = '\0';
    }
    if (tcp_client_connect(ip, TCP_SERVER_PORT)) return;

    // 回退连接默认 IP
    if (strcmp(ip, DEFAULT_TCP_SERVER_IP) != 0) {
        ESP_LOGW(TAG, "fallback to default server %s", DEFAULT_TCP_SERVER_IP);
        if (tcp_client_connect(DEFAULT_TCP_SERVER_IP, TCP_SERVER_PORT)) {
            // 连接成功后，将默认 IP 永久保存到 NVS（断电不丢失）
            if (tcp_server_ip_save_to_nvs(DEFAULT_TCP_SERVER_IP)) {
                ESP_LOGI(TAG, "default server IP saved to NVS");
            } else {
                ESP_LOGE(TAG, "failed to save default server IP to NVS");
            }
        }
    }
}
// ====================================================

bool tcp_client_send(const char *data, int len) {
    int fd;
    uint32_t my_session;
    int total = 0;
    if (!data) return false;
    if (len <= 0) len = strlen(data);
    if (len <= 0) return false;

    tcp_lock();
    if (tcp_client.state != TCP_STATE_CONNECTED || tcp_client.socket_fd < 0) {
        tcp_unlock();
        ESP_LOGW(TAG, "send failed: not connected");
        return false;
    }
    fd = tcp_client.socket_fd;
    my_session = tcp_client.session_id;
    tcp_unlock();

    while (total < len) {
        int sent = send(fd, data + total, len - total, 0);
        if (sent < 0) {
            ESP_LOGE(TAG, "send failed, errno=%d", errno);
            if (tcp_close_socket_if_match(fd, my_session)) tcp_update_state(TCP_STATE_DISCONNECTED);
            return false;
        }
        if (sent == 0) {
            ESP_LOGW(TAG, "send returned 0");
            if (tcp_close_socket_if_match(fd, my_session)) tcp_update_state(TCP_STATE_DISCONNECTED);
            return false;
        }
        total += sent;
    }
    return true;
}

bool tcp_client_send_string(const char *format, ...) {
    char buffer[256];
    va_list args;
    if (!format) return false;
    va_start(args, format);
    int len = vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    if (len < 0 || len >= (int)sizeof(buffer)) {
        ESP_LOGW(TAG, "send string truncated");
        return false;
    }
    return tcp_client_send(buffer, len);
}

void tcp_client_disconnect(void) {
    tcp_close_socket_only();
    tcp_update_state(TCP_STATE_DISCONNECTED);
}

TCP_STATE tcp_client_get_state(void) {
    TCP_STATE s;
    tcp_lock();
    s = tcp_client.state;
    tcp_unlock();
    return s;
}

bool tcp_client_is_connected(void) {
    bool alive = false;
    tcp_lock();
    if (tcp_client.state == TCP_STATE_CONNECTED && tcp_client.socket_fd >= 0) {
        alive = tcp_is_socket_alive(tcp_client.socket_fd);
    }
    tcp_unlock();
    return alive;
}

const char *tcp_client_get_local_ip(void) { return tcp_client.local_ip; }
const char *tcp_client_get_server_ip(void) { return tcp_client.server_ip; }
int tcp_client_get_server_port(void) { return tcp_client.server_port; }

bool tcp_server_ip_save_to_nvs(const char *ip) {
    nvs_handle_t nvs_handle;
    if (!ip || ip[0]=='\0') return false;
    if (nvs_open("tcp_cfg", NVS_READWRITE, &nvs_handle) != ESP_OK) return false;
    esp_err_t err = nvs_set_str(nvs_handle, "server_ip", ip);
    if (err == ESP_OK) err = nvs_commit(nvs_handle);
    nvs_close(nvs_handle);
    if (err == ESP_OK) {
        strncpy(g_tcp_server_ip, ip, sizeof(g_tcp_server_ip)-1);
        g_tcp_server_ip[sizeof(g_tcp_server_ip)-1] = '\0';
        tcp_lock();
        strncpy(tcp_client.server_ip, ip, sizeof(tcp_client.server_ip)-1);
        tcp_client.server_ip[sizeof(tcp_client.server_ip)-1] = '\0';
        tcp_unlock();
        return true;
    }
    ESP_LOGE(TAG, "save server ip failed: %s", esp_err_to_name(err));
    return false;
}

bool tcp_server_ip_load_from_nvs(void) {
    nvs_handle_t nvs_handle;
    size_t required = sizeof(g_tcp_server_ip);
    if (nvs_open("tcp_cfg", NVS_READONLY, &nvs_handle) != ESP_OK) return false;
    esp_err_t err = nvs_get_str(nvs_handle, "server_ip", g_tcp_server_ip, &required);
    nvs_close(nvs_handle);
    if (err == ESP_OK) {
        g_tcp_server_ip[sizeof(g_tcp_server_ip)-1] = '\0';
        return true;
    }
    return false;
}

void tcp_state_handler(TCP_STATE state) {
    if (!system_event_group) return;
    switch (state) {
        case TCP_STATE_CONNECTED:   xEventGroupSetBits(system_event_group, EVENT_TCP_CONNECTED); break;
        case TCP_STATE_DISCONNECTED:
        case TCP_STATE_ERROR:       xEventGroupSetBits(system_event_group, EVENT_TCP_DISCONNECTED); break;
        default: break;
    }
}

void tcp_data_handler(const char *data, int len) {
    char message[256] = {0};
    if (!data || len <= 0) return;
    if (len >= (int)sizeof(message)) len = sizeof(message)-1;
    memcpy(message, data, len);
    message[len] = '\0';
    for (int i = 0; i < len; i++) {
        if (message[i]=='\n' || message[i]=='\r') { message[i]='\0'; break; }
    }
    ESP_LOGI(TAG, "rx: %s", message);
    if (strcmp(message, "hello") == 0) {
        tcp_client_send("ok", 2);
        if (system_event_group) xEventGroupSetBits(system_event_group, EVENT_RECV_HELLO);
    } else if (strcmp(message, "music") == 0) {
        tcp_client_send("ok_music", 8);
        if (system_event_group) xEventGroupSetBits(system_event_group, EVENT_RECV_MUSIC);
    } else if (strcmp(message, "realtime") == 0) {
        tcp_client_send("ok_realtime_speech", 18);
        if (system_event_group) xEventGroupSetBits(system_event_group, EVENT_RECV_REALTIME_SPEECH);
    } else if (strcmp(message, "wakeup") == 0) {
        tcp_client_send("ok_voice_wakeup", 15);
        if (system_event_group) xEventGroupSetBits(system_event_group, EVENT_RECV_VOICE_WAKEUP);
    } else if (strncmp(message, "ota_start:", 10) == 0) {
        const char *url = message + 10;
        if (strlen(url) < sizeof(ota_firmware_url)) {
            strcpy(ota_firmware_url, url);
            tcp_client_send_string("ota_start_ok");
            if (system_event_group) xEventGroupSetBits(system_event_group, EVENT_OTA_START);
        } else {
            tcp_client_send_string("ota_url_too_long");
        }
    } else if (strncmp(message, "ota_url:", 8) == 0) {
        const char *url = message + 8;
        if (strlen(url) < sizeof(ota_firmware_url)) {
            strcpy(ota_firmware_url, url);
            tcp_client_send_string("ota_url_saved");
        } else {
            tcp_client_send_string("ota_url_too_long");
        }
    } else if (strcmp(message, "ota_check") == 0) {
        tcp_client_send_string("ota_check_ok");
        if (system_event_group) xEventGroupSetBits(system_event_group, EVENT_OTA_CHECK);
    } else {
        tcp_client_send_string("unknown_cmd");
    }
}
