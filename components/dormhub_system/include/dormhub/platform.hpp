#pragma once

#include "esp_err.h"

namespace dormhub {

// Initializes only platform services that are safe without optional hardware.
// Board drivers are brought up independently and may report degraded status.
esp_err_t initialize_platform();

}  // namespace dormhub

