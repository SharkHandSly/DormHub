#pragma once

#include <array>
#include <cstddef>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "dormhub/event.hpp"

namespace dormhub {

class EventBus final {
public:
    static EventBus& instance();

    esp_err_t initialize();
    esp_err_t publish(const Event& event, TickType_t timeout_ticks);
    esp_err_t receive(Event& event, TickType_t timeout_ticks);

    EventBus(const EventBus&) = delete;
    EventBus& operator=(const EventBus&) = delete;

private:
    static constexpr UBaseType_t kQueueLength = 24;

    EventBus() = default;

    QueueHandle_t queue_{nullptr};
    StaticQueue_t queue_control_{};
    alignas(Event) std::array<uint8_t, sizeof(Event) * kQueueLength> storage_{};
};

}  // namespace dormhub

