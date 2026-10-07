#pragma once
#include <cstdint>
#include <mutex>
#include "esp_err.h"
namespace dormhub {
struct PipelineSettings {
    uint8_t volume_percent{60};
    uint8_t muted{};
    uint8_t do_not_disturb{1}; // Avoid unrelated alarm-tone writes in file tests.
    uint16_t quiet_start_minute{};
    uint16_t quiet_end_minute{};
};
class Model {
public:
    struct State { PipelineSettings settings; };
    static Model &instance() { static Model model; return model; }
    esp_err_t lock() { mutex_.lock(); return ESP_OK; }
    void unlock() { mutex_.unlock(); }
    State &state() { return state_; }
private:
    std::mutex mutex_;
    State state_;
};
}
