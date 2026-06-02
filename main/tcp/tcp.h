#ifndef _TCP_H_
#define _TCP_H_

#include "header.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TCP_STATE_DISCONNECTED = 0,
    TCP_STATE_CONNECTING,
    TCP_STATE_CONNECTED,
    TCP_STATE_ERROR
} TCP_STATE;

typedef void (*p_tcp_state_callback)(TCP_STATE state);
typedef void (*p_tcp_data_callback)(const char *data, int len);

void tcp_state_handler(TCP_STATE state);
void tcp_data_handler(const char *data, int len);

void try_connect_to_server(void);

void tcp_client_init(p_tcp_state_callback state_cb, p_tcp_data_callback data_cb);
void tcp_client_deinit(void);

bool tcp_client_connect(const char *server_ip, int port);
void tcp_client_disconnect(void);

bool tcp_client_send(const char *data, int len);
bool tcp_client_send_string(const char *format, ...);

TCP_STATE tcp_client_get_state(void);
bool tcp_client_is_connected(void);

const char *tcp_client_get_local_ip(void);
const char *tcp_client_get_server_ip(void);
int tcp_client_get_server_port(void);

bool tcp_server_ip_load_from_nvs(void);
bool tcp_server_ip_save_to_nvs(const char *ip);

#ifdef __cplusplus
}
#endif

#endif