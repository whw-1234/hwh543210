#ifndef SPEAKER_H
#define SPEAKER_H

#include "esp_err.h"
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SPEAKER_I2S_PORT   I2S_NUM_1

esp_err_t speaker_init_stream(int sample_rate);
esp_err_t speaker_start_stream_task(int sample_rate);
esp_err_t speaker_write_stream(const uint8_t *pcm_data, size_t data_len);

bool speaker_stream_enqueue_take_buffer(uint8_t *pcm_data, size_t data_len);

bool speaker_stream_is_idle(void);
bool speaker_stream_wait_idle(uint32_t timeout_ms);
size_t speaker_stream_get_queue_waiting(void);
esp_err_t speaker_play_tone(uint16_t frequency_hz, uint32_t duration_ms, uint32_t sample_rate);
esp_err_t play_normal_pcm_file(const char *file_path);

void start_audio_task(void);

#ifdef __cplusplus
}
#endif

#endif