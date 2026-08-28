#pragma once

#include <cstdint>
#include <ctime>

#include "esp_err.h"

namespace dormhub::board {

struct EnvironmentReading {
    int32_t temperature_centi_c;
    uint32_t humidity_centi_percent;
    bool valid;
};

struct BatteryReading {
    uint16_t millivolts;
    uint8_t percent;
    bool calibrated;
    bool valid;
};

enum class InputAction : uint8_t {
    kNext,
    kPrimary,
    kMenu,
    kRotateLeft,
    kRotateRight,
    kRotaryPress,
    kRotaryLongPress,
    kVoiceStart,
    kVoiceStop,
};

esp_err_t initialize();
esp_err_t read_rtc(std::tm& value, bool& clock_valid);
esp_err_t set_rtc(const std::tm& value);
esp_err_t read_environment(EnvironmentReading& value);
esp_err_t read_battery(BatteryReading& value);
bool sd_mounted();
esp_err_t sd_read_test();
esp_err_t sd_lock(uint32_t timeout_ms);
void sd_unlock();
const char* sd_mount_path();

}  // namespace dormhub::board
