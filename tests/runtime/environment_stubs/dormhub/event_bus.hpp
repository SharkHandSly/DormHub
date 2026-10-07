#pragma once
#include "esp_err.h"
#include "dormhub/event.hpp"
namespace dormhub {
inline Event test_environment_event{};
class EventBus {
public:
    static EventBus& instance() { static EventBus bus; return bus; }
    esp_err_t publish(const Event& event, unsigned) {
        test_environment_event = event;
        return ESP_OK;
    }
};
}  // namespace dormhub
