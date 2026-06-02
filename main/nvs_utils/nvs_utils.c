// nvs_utils.c
#include "nvs_utils.h"
#include "nvs_flash.h"
#include "esp_log.h"

static const char *TAG = "NVS_UTILS";

// ==================== 字符串操作 ====================
esp_err_t nvs_save_str(const char *namespace, const char *key, const char *value)
{
    if (namespace == NULL || key == NULL || value == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(namespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed, ns=%s, err=%s", namespace, esp_err_to_name(err));
        return err;
    }

    err = nvs_set_str(handle, key, value);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }

    nvs_close(handle);
    return err;
}

esp_err_t nvs_load_str(const char *namespace, const char *key, char *out_buf, size_t buf_size)
{
    if (namespace == NULL || key == NULL || out_buf == NULL || buf_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(namespace, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err;
    }

    size_t required = buf_size;
    err = nvs_get_str(handle, key, out_buf, &required);
    nvs_close(handle);

    if (err == ESP_OK) {
        out_buf[buf_size - 1] = '\0';
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "nvs_get_str failed, ns=%s, key=%s, err=%s",
                 namespace, key, esp_err_to_name(err));
    }
    return err;
}

// ==================== 整数操作 ====================
esp_err_t nvs_save_i32(const char *namespace, const char *key, int32_t value)
{
    if (namespace == NULL || key == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(namespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    err = nvs_set_i32(handle, key, value);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

esp_err_t nvs_load_i32(const char *namespace, const char *key, int32_t *out_value)
{
    if (namespace == NULL || key == NULL || out_value == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(namespace, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err;
    }

    err = nvs_get_i32(handle, key, out_value);
    nvs_close(handle);
    return err;
}

// ==================== 删除操作（改名以避免与 IDF 的 nvs_erase_key 冲突） ====================
esp_err_t nvs_erase_cfg_key(const char *namespace, const char *key)
{
    if (namespace == NULL || key == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(namespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    err = nvs_erase_key(handle, key);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

esp_err_t nvs_erase_cfg_namespace(const char *namespace)
{
    if (namespace == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(namespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    err = nvs_erase_all(handle);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}