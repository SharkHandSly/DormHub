#include "dormhub/environment.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

#include "dormhub/board.hpp"
#include "dormhub/event.hpp"
#include "dormhub/event_bus.hpp"
#include "dormhub/storage.hpp"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "nvs.h"

namespace dormhub::environment {
namespace {

constexpr char kTag[] = "environment";
constexpr size_t kMaxSensors = 4;
constexpr size_t kHistoryCapacity = 7 * 24 * 12;
constexpr char kCalibrationNamespace[] = "envcal";
constexpr char kTemperatureOffsetKey[] = "temp_offset";
constexpr int32_t kMaximumTemperatureOffset = 2000;
std::array<SensorDriver, kMaxSensors> s_sensors{};
size_t s_sensor_count;
Reading s_current{};
time_t s_last_log;
TrendPoint* s_history;
size_t s_history_count;
size_t s_history_write;
int32_t s_temperature_offset;
int32_t s_raw_temperature;

void load_temperature_calibration() {
    s_temperature_offset = 0;
    nvs_handle_t handle = 0;
    const esp_err_t open_result = nvs_open(kCalibrationNamespace, NVS_READONLY, &handle);
    if (open_result != ESP_OK) {
        if (open_result != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(kTag, "temperature calibration unavailable: %s; using zero offset",
                     esp_err_to_name(open_result));
        }
        return;
    }
    int32_t offset = 0;
    const esp_err_t result = nvs_get_i32(handle, kTemperatureOffsetKey, &offset);
    nvs_close(handle);
    if (result == ESP_OK && offset >= -kMaximumTemperatureOffset &&
        offset <= kMaximumTemperatureOffset) {
        s_temperature_offset = offset;
        ESP_LOGI(kTag, "temperature calibration loaded offset=%ld centiC",
                 static_cast<long>(offset));
    } else if (result != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(kTag, "invalid temperature calibration (%s, offset=%ld); using zero offset",
                 esp_err_to_name(result), static_cast<long>(offset));
    }
}

Comfort classify(const Reading& value) {
    if (!value.valid) return Comfort::kUnknown;
    if (value.temperature_centi_c >= 3000 && value.humidity_centi_percent >= 7000) return Comfort::kVentilate;
    if (value.temperature_centi_c >= 3000) return Comfort::kHot;
    if (value.temperature_centi_c <= 1600) return Comfort::kCold;
    if (value.humidity_centi_percent >= 7000) return Comfort::kHumid;
    if (value.humidity_centi_percent <= 3500) return Comfort::kDry;
    return Comfort::kComfortable;
}

int32_t dewpoint(int32_t temperature_centi_c, uint32_t humidity_centi_percent) {
    const double temperature = temperature_centi_c / 100.0;
    const double humidity = std::max(1.0, humidity_centi_percent / 100.0);
    constexpr double a = 17.62;
    constexpr double b = 243.12;
    const double gamma = std::log(humidity / 100.0) + a * temperature / (b + temperature);
    return static_cast<int32_t>((b * gamma / (a - gamma)) * 100.0);
}

esp_err_t read_shtc3(Reading& output) {
    board::EnvironmentReading input{};
    const esp_err_t result = board::read_environment(input);
    if (result != ESP_OK) return result;
    if (!input.valid) return ESP_ERR_INVALID_STATE;
    s_raw_temperature = input.temperature_centi_c;
    output.temperature_centi_c = input.temperature_centi_c + s_temperature_offset;
    output.humidity_centi_percent = input.humidity_centi_percent;
    output.valid = input.valid;
    output.dewpoint_centi_c = dewpoint(output.temperature_centi_c, output.humidity_centi_percent);
    output.comfort = classify(output);
    return ESP_OK;
}

void publish_reading(const Reading& reading, time_t now) {
    s_current = reading;
    if (s_last_log == 0 || now - s_last_log >= 5 * 60) {
        const esp_err_t log_result = storage::append_environment(
            now, reading.temperature_centi_c, reading.humidity_centi_percent,
            reading.dewpoint_centi_c, comfort_text(reading.comfort));
        s_history[s_history_write] = {now, reading.temperature_centi_c,
                                      reading.humidity_centi_percent};
        s_history_write = (s_history_write + 1) % kHistoryCapacity;
        s_history_count = std::min(s_history_count + 1, kHistoryCapacity);
        s_last_log = now;
        if (log_result != ESP_OK && log_result != ESP_ERR_NOT_FOUND) {
            ESP_LOGW(kTag, "environment log failed: %s", esp_err_to_name(log_result));
        }
    }
    Event event{};
    event.type = EventType::kSensorUpdated;
    event.source = EventSource::kEnvironment;
    event.value_i32 = reading.temperature_centi_c;
    event.value_u32 = reading.humidity_centi_percent;
    event.timestamp_us = esp_timer_get_time();
    (void)EventBus::instance().publish(event, 0);
}

}  // namespace

esp_err_t initialize() {
    s_sensor_count = 0;
    s_current = {};
    s_current.comfort = Comfort::kUnknown;
    s_last_log = 0;
    s_history_count = 0;
    s_history_write = 0;
    s_raw_temperature = 0;
    load_temperature_calibration();
    s_history = static_cast<TrendPoint*>(heap_caps_calloc(
        kHistoryCapacity, sizeof(TrendPoint), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (s_history == nullptr) return ESP_ERR_NO_MEM;
    if (board::sd_lock(1000) == ESP_OK) {
        FILE* file = std::fopen("/sdcard/data/environment.csv", "rb");
        if (file != nullptr) {
            char line[160]{};
            (void)std::fgets(line, sizeof(line), file);
            long long timestamp = 0;
            double temperature = 0;
            double humidity = 0;
            while (std::fgets(line, sizeof(line), file) != nullptr) {
                if (std::sscanf(line, "%lld,%lf,%lf", &timestamp, &temperature, &humidity) == 3) {
                    s_history[s_history_write] = {
                        static_cast<time_t>(timestamp), static_cast<int32_t>(temperature * 100.0),
                        static_cast<uint32_t>(std::max(0.0, humidity) * 100.0)};
                    s_history_write = (s_history_write + 1) % kHistoryCapacity;
                    s_history_count = std::min(s_history_count + 1, kHistoryCapacity);
                }
            }
            if (timestamp > 0) s_last_log = static_cast<time_t>(timestamp);
            std::fclose(file);
        }
        board::sd_unlock();
    }
    return register_sensor({"SHTC3", read_shtc3});
}

esp_err_t register_sensor(const SensorDriver& driver) {
    if (driver.name == nullptr || driver.read == nullptr) return ESP_ERR_INVALID_ARG;
    if (s_sensor_count >= kMaxSensors) return ESP_ERR_NO_MEM;
    s_sensors[s_sensor_count++] = driver;
    return ESP_OK;
}

esp_err_t sample(time_t now) {
    if (s_sensor_count == 0) return ESP_ERR_INVALID_STATE;
    esp_err_t last_error = ESP_FAIL;
    for (size_t i = 0; i < s_sensor_count; ++i) {
        Reading reading{};
        const esp_err_t result = s_sensors[i].read(reading);
        if (result != ESP_OK || !reading.valid) { last_error = result; continue; }
        publish_reading(reading, now);
        return ESP_OK;
    }
    s_current.valid = false;
    return last_error;
}

esp_err_t calibrate_temperature(int32_t reference_centi_c, time_t now) {
    if (reference_centi_c < -4000 || reference_centi_c > 12500) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_sensor_count == 0 || s_history == nullptr) return ESP_ERR_INVALID_STATE;
    board::EnvironmentReading input{};
    const esp_err_t read_result = board::read_environment(input);
    if (read_result != ESP_OK) return read_result;
    if (!input.valid) return ESP_ERR_INVALID_STATE;
    const int64_t difference = static_cast<int64_t>(reference_centi_c) -
                               input.temperature_centi_c;
    if (difference < -kMaximumTemperatureOffset ||
        difference > kMaximumTemperatureOffset) return ESP_ERR_INVALID_ARG;

    nvs_handle_t handle = 0;
    const esp_err_t open_result = nvs_open(kCalibrationNamespace, NVS_READWRITE, &handle);
    if (open_result != ESP_OK) return open_result;
    esp_err_t result = nvs_set_i32(handle, kTemperatureOffsetKey,
                                  static_cast<int32_t>(difference));
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    if (result != ESP_OK) return result;

    s_temperature_offset = static_cast<int32_t>(difference);
    s_raw_temperature = input.temperature_centi_c;
    Reading reading{};
    reading.temperature_centi_c = reference_centi_c;
    reading.humidity_centi_percent = input.humidity_centi_percent;
    reading.valid = true;
    reading.dewpoint_centi_c = dewpoint(reading.temperature_centi_c,
                                       reading.humidity_centi_percent);
    reading.comfort = classify(reading);
    publish_reading(reading, now);
    ESP_LOGI(kTag, "temperature calibrated raw=%ld reference=%ld offset=%ld centiC",
             static_cast<long>(s_raw_temperature), static_cast<long>(reference_centi_c),
             static_cast<long>(s_temperature_offset));
    return ESP_OK;
}

int32_t raw_temperature_centi_c() { return s_raw_temperature; }
int32_t temperature_offset_centi_c() { return s_temperature_offset; }

const Reading& current() { return s_current; }

const char* comfort_text(Comfort comfort) {
    constexpr const char* names[]{"舒适", "过热", "过冷", "过湿", "过干", "建议通风", "未知"};
    const size_t index = static_cast<size_t>(comfort);
    return index < std::size(names) ? names[index] : "未知";
}

size_t trend(time_t now, uint32_t window_seconds, uint32_t bucket_seconds,
             TrendPoint* output, size_t capacity) {
    if (output == nullptr || capacity == 0 || bucket_seconds == 0 || s_history == nullptr) return 0;
    const time_t start = now - window_seconds;
    size_t written = 0;
    for (time_t bucket = start; bucket < now && written < capacity;
         bucket += bucket_seconds) {
        int64_t temperature_sum = 0;
        uint64_t humidity_sum = 0;
        size_t samples = 0;
        for (size_t i = 0; i < s_history_count; ++i) {
            const size_t index = (s_history_write + kHistoryCapacity - s_history_count + i) %
                                 kHistoryCapacity;
            const TrendPoint& point = s_history[index];
            if (point.timestamp >= bucket && point.timestamp < bucket + bucket_seconds) {
                temperature_sum += point.temperature_centi_c;
                humidity_sum += point.humidity_centi_percent;
                ++samples;
            }
        }
        if (samples > 0) {
            output[written++] = {bucket + bucket_seconds,
                                 static_cast<int32_t>(temperature_sum / samples),
                                 static_cast<uint32_t>(humidity_sum / samples)};
        }
    }
    return written;
}

}  // namespace dormhub::environment
