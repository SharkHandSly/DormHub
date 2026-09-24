#pragma once
#include <cstdint>
using TickType_t = uint32_t;
constexpr int pdTRUE = 1;
constexpr int pdPASS = 1;
constexpr uint32_t portMAX_DELAY = UINT32_MAX;
#define pdMS_TO_TICKS(ms) (ms)
inline void vTaskDelay(uint32_t) {}
