#pragma once

#include <cstdint>
#include <ctime>

#include "esp_err.h"

namespace dormhub::focus {

enum class Preset : uint8_t { kTwentyFiveFive, kFiftyTen, kCustom };

esp_err_t configure(Preset preset, uint16_t work_minutes = 25,
                    uint16_t break_minutes = 5, const char* subject = "自主学习");
esp_err_t toggle();
esp_err_t complete();
esp_err_t abandon();
esp_err_t start_task(uint8_t task_id, uint16_t work_minutes = 25, uint16_t break_minutes = 5);
esp_err_t confirm_task(bool completed);
bool tick(uint32_t elapsed_seconds, time_t now, const std::tm& local);

}  // namespace dormhub::focus
