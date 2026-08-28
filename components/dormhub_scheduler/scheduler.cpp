#include "dormhub/scheduler.hpp"

#include "dormhub/event.hpp"
#include "dormhub/event_bus.hpp"
#include "dormhub/model.hpp"
#include "esp_timer.h"

namespace dormhub::scheduler {
namespace { bool s_ringing; }

esp_err_t initialize() { s_ringing = false; return ESP_OK; }

bool tick(time_t now, const std::tm& local) {
    if (!Model::instance().check_alarm(now, local)) return false;
    s_ringing = true;
    Event event{};
    event.type = EventType::kAlarmTriggered;
    event.source = EventSource::kScheduler;
    event.timestamp_us = esp_timer_get_time();
    (void)EventBus::instance().publish(event, 0);
    return true;
}

esp_err_t snooze(time_t now) {
    const esp_err_t result = Model::instance().snooze_active_alarm(now);
    if (result == ESP_OK) s_ringing = false;
    return result;
}

void dismiss() { Model::instance().dismiss_alarm(); s_ringing = false; }
bool ringing() { return s_ringing; }

}  // namespace dormhub::scheduler
