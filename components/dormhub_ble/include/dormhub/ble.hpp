#pragma once

#include "esp_err.h"

namespace dormhub::ble {
esp_err_t initialize();
bool running();
}  // namespace dormhub::ble
