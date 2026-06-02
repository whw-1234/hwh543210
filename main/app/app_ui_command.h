#ifndef APP_UI_COMMAND_H
#define APP_UI_COMMAND_H

#ifdef __cplusplus
extern "C" {
#endif

void app_ui_cmd_connect_tcp(const char *ip);
void app_ui_cmd_start_ota(const char *url);
void app_ui_cmd_report_led(const char *state);
void app_ui_cmd_report_air(const char *state);

#ifdef __cplusplus
}
#endif

#endif // APP_UI_COMMAND_H