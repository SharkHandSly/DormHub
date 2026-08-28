#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>
#include "esp_err.h"

namespace dormhub::audio {

esp_err_t initialize();
bool available();
esp_err_t apply_settings();
void set_alarm(bool active);
bool alarm_active();
esp_err_t play_wav(const char* relative_path);
esp_err_t play_mp3(const char* relative_path);
void stop_playback();
bool playback_active();
esp_err_t begin_capture();
esp_err_t read_capture(void* samples, size_t bytes);
void end_capture();
bool microphone_active();

}  // namespace dormhub::audio
