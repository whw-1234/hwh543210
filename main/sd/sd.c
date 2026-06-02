#include "sd.h"  // 包含 SD 卡相关头文件（通常定义 MOUNT_POINT、MAX_CHAR_SIZE 等）
#include <time.h>  // 时间函数
#include <sys/stat.h>  // 文件状态
#include <unistd.h>  // 文件操作
#include "esp_log.h"

#define TAG "SD"

// 全局SD卡句柄，保存挂载状态
static sdmmc_card_t *g_card = NULL;

// ==================== 写入文本文件 ====================
/**
 * @brief 向指定路径写入字符串数据（文本模式）
 * @param path 文件完整路径（如 "/sdcard/test.txt"）
 * @param data 要写入的字符串
 * @return esp_err_t 操作结果
 */
esp_err_t write_file(const char *path, const char *data)
{
    ESP_LOGI(TAG, "正在写入文件");
    FILE *f = fopen(path, "w");  // 以文本写入模式打开
    if (f == NULL) {
        ESP_LOGE(TAG, "打开文件失败（路径：%s）", path);
        return ESP_FAIL;
    }
    fprintf(f, "%s", data);      // 写入字符串
    fclose(f);
    ESP_LOGI(TAG, "文件写入成功");
    return ESP_OK;
}

// ==================== 读取文本文件 ====================
/**
 * @brief 从指定路径读取第一行文本内容
 * @param path 文件完整路径
 * @return esp_err_t 操作结果（注意：未返回内容，仅验证可读性）
 */
esp_err_t read_file(const char *path)
{
    ESP_LOGI(TAG, "正在读取文件");
    FILE *f = fopen(path, "r");  // 以文本读取模式打开
    if (f == NULL) {
        ESP_LOGE(TAG, "打开文件失败（路径：%s）", path);
        return ESP_FAIL;
    }

    char *line = heap_caps_malloc(MAX_CHAR_SIZE, MALLOC_CAP_8BIT);
    if (line == NULL) {
        ESP_LOGE(TAG, "内存分配失败");
        fclose(f);
        return ESP_FAIL;
    }
    if (fgets(line, MAX_CHAR_SIZE, f) == NULL) {
        heap_caps_free(line);
        fclose(f);
        ESP_LOGE(TAG, "读取文件内容失败");
        return ESP_FAIL;
    }
    fclose(f);

    // 移除可能存在的换行符（\n）
    char *pos = strchr(line, '\n');
    if (pos) {
        *pos = '\0';
    }
    ESP_LOGI(TAG, "文件内容已读取");
    heap_caps_free(line);  // 释放堆内存
    return ESP_OK;
}

// ==================== 初始化 SD 卡 ====================
/**
 * @brief 初始化并挂载 SD 卡到虚拟文件系统（VFS）
 * @return esp_err_t 初始化结果
 */
esp_err_t init_sd_card(void)
{
    esp_err_t ret;

    // FAT 文件系统挂载配置
    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = true,   // 挂载失败时自动格式化
        .max_files = 5,                   // 最大同时打开文件数
        .allocation_unit_size = 16 * 1024 // 分配单元大小（16KB）
    };
    
    ESP_LOGI(TAG, "挂载配置: format_if_mount_failed=%d, max_files=%d",
             mount_config.format_if_mount_failed, mount_config.max_files);

    sdmmc_card_t *card;  // SD 卡句柄

    ESP_LOGI(TAG, "开始初始化 SD 卡...");

    // 使用默认 SDMMC 主机配置（1-bit 模式）
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = 5000;  // 降低频率至 5MHz（提高兼容性）

    // 配置 SD 卡插槽引脚
    sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_config.width = 1;     // 使用 1-bit 数据总线（节省 GPIO）

    // 自定义 GPIO 引脚（根据您的硬件连接）
    slot_config.clk = 5;      // CLK 时钟线
    slot_config.cmd = 6;      // CMD 命令线
    slot_config.d0 = 4;        // D0 数据线（1-bit 模式只需 D0）

    // 禁用内部上拉电阻（外部电路应提供上拉）
    slot_config.flags &= ~SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    
    ESP_LOGI(TAG, "GPIO配置: CLK=%d, CMD=%d, D0=%d",
             slot_config.clk, slot_config.cmd, slot_config.d0);

    // 验证GPIO引脚配置
    if (slot_config.clk < 0 || slot_config.cmd < 0 || slot_config.d0 < 0) {
        ESP_LOGE(TAG, "GPIO引脚配置无效");
        return ESP_ERR_INVALID_ARG;
    }

    ESP_LOGI(TAG, "正在挂载文件系统...");
    ret = esp_vfs_fat_sdmmc_mount(
        MOUNT_POINT,           // 挂载点（如 "/sdcard"，需在 sd.h 中定义）
        &host,                 // 主机配置
        &slot_config,          // 插槽配置
        &mount_config,         // 文件系统配置
        &card                  // 输出：SD 卡信息
    );

    if (ret != ESP_OK) {
        if (ret == ESP_FAIL) {
            ESP_LOGE(TAG, "文件系统挂载失败（可能是卡损坏或未格式化）");
        } else {
            ESP_LOGE(TAG, "SD 卡硬件初始化失败（检查接线和电源）");
        }
        return ret;
    }

    // 打印 SD 卡基本信息（容量、类型等）
    ESP_LOGI(TAG, "SD 卡信息：");
    sdmmc_card_print_info(stdout, card);

    // 验证文件系统真正挂载成功
    ESP_LOGI(TAG, "验证文件系统挂载状态...");
    DIR *dir = opendir(MOUNT_POINT);
    if (dir) {
        ESP_LOGI(TAG, "成功打开挂载点目录: %s", MOUNT_POINT);
        closedir(dir);
    } else {
        ESP_LOGE(TAG, "无法打开挂载点目录 %s: %s", MOUNT_POINT, strerror(errno));
        esp_vfs_fat_sdcard_unmount(MOUNT_POINT, card);
        return ESP_FAIL;
    }

    // === 执行读写测试 ===
    const char *test_file = MOUNT_POINT "/test.txt";
    char data[MAX_CHAR_SIZE] = "Test Data";
    
    // 测试写入
    ESP_LOGI(TAG, "创建测试文件: %s", test_file);
    ret = write_file(test_file, data);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "测试文件写入失败: %s", test_file);
        esp_vfs_fat_sdcard_unmount(MOUNT_POINT, card);
        return ret;
    }
    ESP_LOGI(TAG, "测试文件写入成功");

    // 测试读取
    ret = read_file(test_file);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "测试文件读取失败: %s", test_file);
        esp_vfs_fat_sdcard_unmount(MOUNT_POINT, card);
        return ret;
    }
    ESP_LOGI(TAG, "测试文件读取成功");

    // 验证测试文件确实存在
    struct stat st;
    if (stat(test_file, &st) != 0) {
        ESP_LOGE(TAG, "测试文件验证失败: %s 不存在", test_file);
        esp_vfs_fat_sdcard_unmount(MOUNT_POINT, card);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "测试文件验证成功: %s (大小: %ld 字节)", test_file, (long)st.st_size);

    ESP_LOGI(TAG, "SD 卡挂载点：%s", MOUNT_POINT);
    ESP_LOGI(TAG, "SD 卡读写测试通过");

    // 保存SD卡句柄到全局变量，供后续使用
    g_card = card;
    ESP_LOGI(TAG, "SD卡句柄已保存: %p", (void*)g_card);
    
    return ESP_OK;
}

// ==================== 将 WAV 数据写入 SD 卡 ====================
/**
 * @brief 将原始 WAV 数据（含文件头）保存为二进制文件
 * @param filename 文件名（如 "rec.wav"）
 * @param data 完整的 WAV 数据（含 44 字节头 + 音频数据）
 * @param size 数据总字节数
 * @return esp_err_t 写入结果
 */
esp_err_t write_wav_to_sdcard(const char *filename, const uint8_t *data, size_t size)
{
    // 构建完整路径：/sdcard/filename
    char full_path[256];  // 路径缓冲区
    int ret = snprintf(full_path, sizeof(full_path), "%s/%s", MOUNT_POINT, filename);
    if (ret < 0 || ret >= sizeof(full_path)) {
        ESP_LOGE(TAG, "文件路径过长 %s/%s", MOUNT_POINT, filename);
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "正在写入 WAV 文件：%s（大小：%u 字节）", full_path, (unsigned int)size);

    // 以二进制写入模式打开文件
    FILE *f = fopen(full_path, "wb");
    if (!f) {
        ESP_LOGE(TAG, "无法创建 WAV 文件：%s", full_path);
        ESP_LOGE(TAG, "错误详情：%s (errno=%d)", strerror(errno), errno);

        // 详细诊断
        struct stat st;
        if (stat(MOUNT_POINT, &st) != 0) {
            ESP_LOGE(TAG, "挂载点 %s 不存在或无法访问", MOUNT_POINT);
        } else {
            ESP_LOGI(TAG, "挂载点存在，模式：0x%lx", (unsigned long)st.st_mode);
            if (!S_ISDIR(st.st_mode)) {
                ESP_LOGE(TAG, "%s 不是目录", MOUNT_POINT);
            }
        }

        // 检查目录是否可写
        DIR *dir_test = opendir(MOUNT_POINT);
        if (dir_test) {
            ESP_LOGI(TAG, "可以打开目录 %s", MOUNT_POINT);
            closedir(dir_test);
        } else {
            ESP_LOGE(TAG, "无法打开目录 %s: %s", MOUNT_POINT, strerror(errno));
        }
        
        return ESP_FAIL;
    }

    // 写入全部数据
    size_t written = fwrite(data, 1, size, f);
    fclose(f);

    if (written != size) {
        ESP_LOGE(TAG, "WAV 文件写入不完整，期望 %u 字节，实际写入 %u 字节",
                 (unsigned int)size, (unsigned int)written);
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "WAV 文件写入成功：%s", full_path);
    return ESP_OK;
}

// ==================== SD 卡诊断工具 ====================
/**
 * @brief 全面诊断 SD 卡状态：挂载点、目录、读写权限等
 */
void diagnose_sd_card(void)
{
    ESP_LOGI(TAG, "=== SD 卡诊断开始 ===");

    struct stat st;
    int stat_result = stat(MOUNT_POINT, &st);  // 检查挂载点是否存在
    ESP_LOGI(TAG, "stat() 返回值：%d, errno：%d", stat_result, errno);

    if (stat_result != 0) {
        ESP_LOGE(TAG, "挂载点 %s 不存在", MOUNT_POINT);
        ESP_LOGE(TAG, "错误详情：%s", strerror(errno));
        return;
    }
    ESP_LOGI(TAG, "挂载点存在");

    // 检查是否为目录
    if (!S_ISDIR(st.st_mode)) {
        ESP_LOGE(TAG, "%s 不是一个目录", MOUNT_POINT);
        ESP_LOGE(TAG, "文件模式：0x%lx", (unsigned long)st.st_mode);
        return;
    }
    ESP_LOGI(TAG, "%s 是有效目录", MOUNT_POINT);

    // === 创建测试文件 ===
    // 优化：使用动态分配减少栈压力
    char *test_path = heap_caps_malloc(256, MALLOC_CAP_8BIT);
    char *full_entry_path = heap_caps_malloc(256, MALLOC_CAP_8BIT);
    
    if (!test_path || !full_entry_path) {
        ESP_LOGE(TAG, "内存分配失败");
        if (test_path) heap_caps_free(test_path);
        if (full_entry_path) heap_caps_free(full_entry_path);
        return;
    }

    int path_len = snprintf(test_path, 256, "%s/di.txt", MOUNT_POINT);
    if (path_len < 0 || path_len >= 256) {
        ESP_LOGE(TAG, "测试路径过长或无效");
        heap_caps_free(test_path);
        heap_caps_free(full_entry_path);
        return;
    }

    // 尝试写入测试文件
    FILE *f = fopen(test_path, "w");
    if (!f) {
        ESP_LOGE(TAG, "无法创建测试文件：%s", test_path);
        ESP_LOGE(TAG, "错误：%s（errno=%d）", strerror(errno), errno);
        heap_caps_free(test_path);
        heap_caps_free(full_entry_path);
        return;
    }
    fprintf(f, "SD card diagnosis test");
    fclose(f);
    ESP_LOGI(TAG, "测试文件创建成功");

    // 尝试读取测试文件
    f = fopen(test_path, "r");
    if (!f) {
        ESP_LOGE(TAG, "无法读取测试文件");
        unlink(test_path);
        heap_caps_free(test_path);
        heap_caps_free(full_entry_path);
        return;
    }
    fclose(f);
    ESP_LOGI(TAG, "测试文件读取成功");

    // 清理测试文件
    unlink(test_path);
    ESP_LOGI(TAG, "测试文件清理成功");

    // === 列出目录内容 ===
    ESP_LOGI(TAG, "目录 %s 中的内容：", MOUNT_POINT);
    DIR *dir = opendir(MOUNT_POINT);
    if (dir) {
        struct dirent *entry;
        int count = 0;

        while ((entry = readdir(dir)) != NULL) {
            if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
                continue;
            }

            // 构建完整路径以获取文件信息
            int required = snprintf(full_entry_path, 256,
                                   "%s/%s", MOUNT_POINT, entry->d_name);
            if (required < 0 || required >= 256) {
                ESP_LOGW(TAG, "  - %s（路径过长）", entry->d_name);
            } else {
                if (stat(full_entry_path, &st) == 0) {
                    if (S_ISDIR(st.st_mode)) {
                        ESP_LOGI(TAG, "  [DIR] %s/（大小：%ld 字节）",
                                 entry->d_name, (long)st.st_size);
                    } else {
                        ESP_LOGI(TAG, "  [FILE] %s（大小：%ld 字节）",
                                 entry->d_name, (long)st.st_size);
                    }
                } else {
                    ESP_LOGW(TAG, "  - %s（无法获取信息）", entry->d_name);
                }
            }
            count++;
        }
        closedir(dir);
        ESP_LOGI(TAG, "总计：%d 个文件/目录", count);
    } else {
        ESP_LOGE(TAG, "无法打开目录（可能权限问题）");
    }

    heap_caps_free(test_path);
    heap_caps_free(full_entry_path);

    ESP_LOGI(TAG, "=== 诊断完成 ===");
}

// ==================== 详细文件错误诊断 ====================
void diagnose_file_error(const char *filepath)
{
    ESP_LOGI(TAG, "=== 文件错误诊断: %s ===", filepath);

    // 1. 检查errno
    ESP_LOGI(TAG, "errno = %d (%s)", errno, strerror(errno));

    // 2. 检查挂载点
    struct stat st;
    if (stat(MOUNT_POINT, &st) != 0) {
        ESP_LOGE(TAG, "挂载点 %s 不存在", MOUNT_POINT);
        return;
    }

    if (!S_ISDIR(st.st_mode)) {
        ESP_LOGE(TAG, "%s 不是目录", MOUNT_POINT);
        return;
    }

    ESP_LOGI(TAG, "挂载点存在且是目录");
    
    // 3. 检查目录权限
    DIR *dir = opendir(MOUNT_POINT);
    if (dir) {
        ESP_LOGI(TAG, "可以打开挂载点目录");

        // 列出目录内容
        struct dirent *entry;
        int file_count = 0;
        ESP_LOGI(TAG, "目录内容:");
        while ((entry = readdir(dir)) != NULL && file_count < 10) {
            if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) {
                char full_path[256];
                int ret = snprintf(full_path, sizeof(full_path), "%s/%s", MOUNT_POINT, entry->d_name);
                if (ret < 0 || ret >= sizeof(full_path)) {
                    ESP_LOGW(TAG, "  - %s（路径过长）", entry->d_name);
                    continue;
                }
                if (stat(full_path, &st) == 0) {
                    ESP_LOGI(TAG, "  %s (%ld bytes)", entry->d_name, (long)st.st_size);
                }
                file_count++;
            }
        }
        closedir(dir);
    } else {
        ESP_LOGE(TAG, "无法打开挂载点目录: %s", strerror(errno));
    }
    
    // 4. 检查具体文件路径
    char *dir_path = strdup(filepath);
    if (dir_path == NULL) {
        ESP_LOGE(TAG, "内存分配失败，无法检查父目录");
        return;
    }
    char *last_slash = strrchr(dir_path, '/');
    if (last_slash && last_slash != dir_path) {
        *last_slash = '\0'; // 获取目录部分
        
        if (stat(dir_path, &st) == 0) {
            ESP_LOGI(TAG, "父目录存在: %s", dir_path);
        } else {
            ESP_LOGE(TAG, "父目录不存在: %s", dir_path);
        }
    }
    free(dir_path);
    
    // 5. 尝试创建测试文件
    char test_file[256];
    snprintf(test_file, sizeof(test_file), "%s/test_%ld.tmp", MOUNT_POINT, (long)time(NULL));
    
    FILE *f = fopen(test_file, "w");
    if (f) {
        ESP_LOGI(TAG, "可以创建测试文件: %s", test_file);
        fclose(f);
        unlink(test_file);
    } else {
        ESP_LOGE(TAG, "无法创建测试文件 %s: %s", test_file, strerror(errno));
    }

    ESP_LOGI(TAG, "=== 诊断完成 ===");
}

// ==================== 检查SD卡是否就绪 ====================
bool check_sd_card_ready(void)
{
    ESP_LOGI(TAG, "检查SD卡就绪状态...");

    // 首先检查全局SD卡句柄
    if (g_card == NULL) {
        ESP_LOGE(TAG, "SD卡未挂载（句柄为NULL）");
        return false;
    }

    ESP_LOGI(TAG, "SD卡句柄有效: %p", (void*)g_card);

    struct stat st;

    // 检查挂载点是否存在
    if (stat(MOUNT_POINT, &st) != 0) {
        ESP_LOGE(TAG, "SD卡挂载点 %s 不存在 (errno=%d: %s)", MOUNT_POINT, errno, strerror(errno));
        return false;
    }

    // 检查是否为目录
    if (!S_ISDIR(st.st_mode)) {
        ESP_LOGE(TAG, "%s 不是一个有效的目录 (mode=0x%lx)", MOUNT_POINT, (unsigned long)st.st_mode);
        return false;
    }

    ESP_LOGI(TAG, "挂载点存在且是目录");
    
    // 尝试创建测试文件
    char test_path[256];
    snprintf(test_path, sizeof(test_path), "%s/test_%ld.tmp", MOUNT_POINT, (long)time(NULL));
    
    FILE *f = fopen(test_path, "w");
    if (!f) {
        ESP_LOGE(TAG, "无法创建测试文件 %s: %s", test_path, strerror(errno));
        return false;
    }

    fprintf(f, "test");
    fclose(f);

    // 删除测试文件
    if (unlink(test_path) != 0) {
        ESP_LOGE(TAG, "无法删除测试文件 %s: %s", test_path, strerror(errno));
    }

    ESP_LOGI(TAG, "SD卡状态检查通过");
    return true;
}

// ==================== 重新初始化SD卡（如果需要） ====================
esp_err_t reinit_sd_card_if_needed(void)
{
    // 如果SD卡已经挂载且状态正常，直接返回成功
    if (g_card != NULL && check_sd_card_ready()) {
        ESP_LOGI(TAG, "SD卡状态正常，无需重新初始化");
        return ESP_OK;
    }

    ESP_LOGW(TAG, "SD卡状态异常，需要重新初始化");

    // 如果之前挂载过，先卸载
    if (g_card != NULL) {
        ESP_LOGI(TAG, "正在卸载现有的SD卡挂载...");
        esp_vfs_fat_sdcard_unmount(MOUNT_POINT, g_card);
        g_card = NULL;
        vTaskDelay(pdMS_TO_TICKS(100)); // 短暂延时
    }

    // 重新初始化SD卡
    ESP_LOGI(TAG, "正在重新初始化SD卡...");
    return init_sd_card();
}