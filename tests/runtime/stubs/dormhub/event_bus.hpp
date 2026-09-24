#pragma once
#include "dormhub/event.hpp"
#include "esp_err.h"
namespace dormhub {
class EventBus {
public:
    static EventBus& instance() { static EventBus bus; return bus; }
    int publish(const Event&, unsigned) { return ESP_OK; }
};
}
