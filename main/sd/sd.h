#ifndef __SD_H__
#define __SD_H__
#include "header.h"
#define MAX_CHAR_SIZE 64
#define MOUNT_POINT "/sdcard"  // 末尾没有斜杠！
esp_err_t write_file(const char *path, const char *data);
esp_err_t read_file(const char *path);
esp_err_t init_sd_card(void);
esp_err_t write_wav_to_sdcard(const char *filename, const uint8_t *data, size_t size);
void diagnose_sd_card(void);
bool check_sd_card_ready(void);
void diagnose_file_error(const char *filepath);
#endif