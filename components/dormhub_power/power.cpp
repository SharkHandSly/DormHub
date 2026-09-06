#include "dormhub/power.hpp"

#include "dormhub/event.hpp"
#include "dormhub/event_bus.hpp"
#include "dormhub/model.hpp"
#include "dormhub/storage.hpp"
#include "esp_log.h"
#include "esp_timer.h"

namespace dormhub::power {
namespace {

constexpr char kTag[] = "power";
State s_state = State::kActive;
int64_t s_last_activity_us;
bool s_low_battery_latched;

void transition(State next) {
    if (next == s_state) return;
    if (next == State::kSleep || next == State::kLowBattery) {
        (void)Model::instance().save();
        (void)storage::sync_model_files();
    }
    s_state = next;
    Event event{};
    event.type = EventType::kPowerStateChanged;
    event.source = EventSource::kPower;
    event.value_u32 = static_cast<uint32_t>(next);
    event.timestamp_us = esp_timer_get_time();
    (void)EventBus::instance().publish(event, 0);
    ESP_LOGI(kTag, "state=%s", state_text(next));
}

}  // namespace

esp_err_t initialize() {
    s_state = State::kActive;
    s_last_activity_us = esp_timer_get_time();
    s_low_battery_latched = false;
    return ESP_OK;
}

void notify_activity() {
    s_last_activity_us = esp_timer_get_time();
    if (s_state != State::kLowBattery) transition(State::kActive);
}

State update(uint8_t battery_percent, bool battery_valid, bool focus_active,
             bool alarm_active) {
    if (battery_valid && battery_percent <= 10) s_low_battery_latched = true;
    else if (battery_valid && battery_percent >= 15) s_low_battery_latched = false;
    if (s_low_battery_latched) {
        transition(State::kLowBattery);
        return s_state;
    }
    if (focus_active || alarm_active) {
        s_last_activity_us = esp_timer_get_time();
        transition(State::kActive);
        return s_state;
    }
    uint16_t idle_seconds = 120;
    uint16_t sleep_seconds = 900;
    Model& model = Model::instance();
    if (model.lock() == ESP_OK) {
        idle_seconds = model.state().settings.idle_timeout_seconds;
        sleep_seconds = model.state().settings.sleep_timeout_seconds;
        model.unlock();
    }
    const uint32_t inactive_seconds = static_cast<uint32_t>(
        (esp_timer_get_time() - s_last_activity_us) / 1000000);
    if (inactive_seconds >= sleep_seconds) transition(State::kSleep);
    else if (inactive_seconds >= idle_seconds) transition(State::kIdle);
    else transition(State::kActive);
    return s_state;
}

State current() { return s_state; }

const char* state_text(State state) {
    constexpr const char* names[]{"使用中", "空闲", "低刷新待机", "低电量"};
    const auto index = static_cast<unsigned>(state);
    return index < 4 ? names[index] : "未知";
}

}  // namespace dormhub::power
