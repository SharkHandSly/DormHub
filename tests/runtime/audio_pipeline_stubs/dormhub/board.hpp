#pragma once
#include <cstdint>
#include "esp_err.h"
namespace dormhub::board {
esp_err_t sd_lock(uint32_t timeout_ms);
void sd_unlock();
}
