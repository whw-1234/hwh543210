// nvs_utils.h (修正版)
#ifndef NVS_UTILS_H
#define NVS_UTILS_H

#include "esp_err.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t nvs_save_str(const char *namespace, const char *key, const char *value);
esp_err_t nvs_load_str(const char *namespace, const char *key, char *out_buf, size_t buf_size);
esp_err_t nvs_save_i32(const char *namespace, const char *key, int32_t value);
esp_err_t nvs_load_i32(const char *namespace, const char *key, int32_t *out_value);

// 改名，避免与 IDF 的 nvs_erase_key 冲突
esp_err_t nvs_erase_cfg_key(const char *namespace, const char *key);
esp_err_t nvs_erase_cfg_namespace(const char *namespace);

#ifdef __cplusplus
}
#endif

#endif // NVS_UTILS_H