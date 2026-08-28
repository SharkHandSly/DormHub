#pragma once

#include <cstdint>
#include "esp_err.h"

namespace dormhub::power {

enum class State : uint8_t { kActive, kIdle, kSleep, kLowBattery };

esp_err_t initialize();
void notify_activity();
State update(uint8_t battery_percent, bool battery_valid, bool focus_active,
             bool alarm_active);
State current();
const char* state_text(State state);

}  // namespace dormhub::power
