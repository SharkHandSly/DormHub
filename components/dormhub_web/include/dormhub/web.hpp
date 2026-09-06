#pragma once

#include "esp_err.h"

namespace dormhub::web {

esp_err_t ensure_management_password();
esp_err_t initialize();
bool running();
bool station_connected();
const char* access_point_ssid();
const char* address();

}  // namespace dormhub::web
