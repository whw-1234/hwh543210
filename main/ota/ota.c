#include "ota.h"
#include <string.h>
#include <stdlib.h>
#include "esp_log.h"
#include "esp_https_ota.h"
#include "esp_system.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"

static const char *TAG = "OTA";

void ota_task(void *pvParameters)
{
    char *firmware_url = (char *)pvParameters;
    esp_err_t ret = ESP_FAIL;

    if (firmware_url == NULL || strlen(firmware_url) == 0) {
        ESP_LOGE(TAG, "固件 URL 为空");
        goto cleanup;
    }

    if (strncmp(firmware_url, "https://", 8) != 0 &&
        strncmp(firmware_url, "http://", 7) != 0) {
        ESP_LOGE(TAG, "固件 URL 非法: %s", firmware_url);
        goto cleanup;
    }

    size_t free_heap = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    size_t largest_block = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    ESP_LOGI(TAG, "free_heap=%u, largest_block=%u", free_heap, largest_block);

    if (free_heap < 100 * 1024) {
        ESP_LOGE(TAG, "内存不足，无法安全升级");
        goto cleanup;
    }

    ESP_LOGI(TAG, "开始升级: %s", firmware_url);

    esp_http_client_config_t http_config = {
        .url = firmware_url,
        .timeout_ms = 30000,
        .keep_alive_enable = true,
        .buffer_size = 2048,
        .buffer_size_tx = 1024,
        // 正式环境不建议开启
        .skip_cert_common_name_check = true,
    };

    esp_https_ota_config_t ota_config = {
        .http_config = &http_config,
    };

    ESP_LOGI(TAG, "正在下载并烧录固件...");
    ret = esp_https_ota(&ota_config);

    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "升级成功，准备重启");
        free(firmware_url);
        firmware_url = NULL;
        vTaskDelay(pdMS_TO_TICKS(2000));
        esp_restart();
    } else {
        ESP_LOGE(TAG, "升级失败: %s", esp_err_to_name(ret));
    }

cleanup:
    if (firmware_url) {
        free(firmware_url);
    }
    ESP_LOGI(TAG, "OTA 任务结束");
    vTaskDelete(NULL);
}

const char* ota_get_current_version(void)
{
    const esp_app_desc_t *app_desc = esp_app_get_description();
    return app_desc->version;
}