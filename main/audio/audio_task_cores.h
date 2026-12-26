// Core affinity of the audio service's own tasks.
//
// Stock: no affinity (the scheduler may run them on either core). The
// cyberdeck board renders its UI on core 1 and its AFE / MultiNet wake word,
// Opus codec and audio output tasks run above the LVGL task's priority, so on
// that board they are created on core 0 (CLAUDE.md rule 38, PR #49). Other
// boards keep tskNO_AFFINITY.
#pragma once

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#if defined(CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_LCD_3_49_V2_CYBERDECK)
#define AUDIO_HEAVY_TASK_CORE 0
#else
#define AUDIO_HEAVY_TASK_CORE tskNO_AFFINITY
#endif
