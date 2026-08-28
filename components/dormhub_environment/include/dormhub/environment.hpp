#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>

#include "esp_err.h"

namespace dormhub::environment {

enum class Comfort : uint8_t { kComfortable, kHot, kCold, kHumid, kDry, kVentilate, kUnknown };

struct Reading {
    int32_t temperature_centi_c;
    uint32_t humidity_centi_percent;
    int32_t dewpoint_centi_c;
    Comfort comfort;
    bool valid;
};

using SensorRead = esp_err_t (*)(Reading& reading);

struct SensorDriver {
    const char* name;
    SensorRead read;
};

struct TrendPoint {
    time_t timestamp;
    int32_t temperature_centi_c;
    uint32_t humidity_centi_percent;
};

esp_err_t initialize();
esp_err_t register_sensor(const SensorDriver& driver);
esp_err_t sample(time_t now);
const Reading& current();
const char* comfort_text(Comfort comfort);
size_t trend(time_t now, uint32_t window_seconds, uint32_t bucket_seconds,
             TrendPoint* output, size_t capacity);

}  // namespace dormhub::environment
