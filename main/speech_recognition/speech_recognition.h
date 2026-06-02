#ifndef __SPEECH_RECOGNITION_H
#define __SPEECH_RECOGNITION_H

#include "header.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void start_speech_recognition_task(void);
void speech_recognition_task(void *pvParameters);

void start_realtime_speech_recognition_task(void);
void realtime_speech_recognition_task(void *pvParameters);

void start_voice_wakeup_task(void);
void voice_wakeup_task(void *pvParameters);

void start_mic_raw_monitor_task(void);

void speech_omni_prepare_connection_async(void);
void speech_omni_release_connection(void);
bool speech_omni_is_preconnected(void);

#ifdef __cplusplus
}
#endif

#endif
