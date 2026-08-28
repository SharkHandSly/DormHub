#include "dormhub/event_bus.hpp"

namespace dormhub {

EventBus& EventBus::instance() {
    static EventBus event_bus;
    return event_bus;
}

esp_err_t EventBus::initialize() {
    if (queue_ != nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    queue_ = xQueueCreateStatic(kQueueLength, sizeof(Event), storage_.data(),
                                &queue_control_);
    return queue_ == nullptr ? ESP_ERR_NO_MEM : ESP_OK;
}

esp_err_t EventBus::publish(const Event& event, TickType_t timeout_ticks) {
    if (queue_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    return xQueueSend(queue_, &event, timeout_ticks) == pdPASS ? ESP_OK
                                                               : ESP_ERR_TIMEOUT;
}

esp_err_t EventBus::receive(Event& event, TickType_t timeout_ticks) {
    if (queue_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    return xQueueReceive(queue_, &event, timeout_ticks) == pdPASS
               ? ESP_OK
               : ESP_ERR_TIMEOUT;
}

}  // namespace dormhub

