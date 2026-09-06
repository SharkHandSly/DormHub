#pragma once

#include <cstdint>

#include "esp_err.h"

namespace dormhub::ble {
esp_err_t initialize();
bool running();
uint32_t pairing_passkey();
}  // namespace dormhub::ble
