#pragma once

#include "esp_err.h"

namespace dormhub::voice {

esp_err_t initialize();
esp_err_t start_push_to_talk();
void stop_push_to_talk();
bool listening();
const char* command_text(int command_id);

}  // namespace dormhub::voice
