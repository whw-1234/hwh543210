#ifndef OTA_H
#define OTA_H
#include "header.h"

// OTA核心函数（阻塞式，升级完成后自动重启）
esp_err_t ota_start(const char* firmware_url);
void ota_task(void *pvParameters);
// 获取当前固件版本
const char* ota_get_current_version(void);

#endif