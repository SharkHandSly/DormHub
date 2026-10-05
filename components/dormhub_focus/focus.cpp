#include "dormhub/focus.hpp"

#include "dormhub/event.hpp"
#include "dormhub/event_bus.hpp"
#include "dormhub/model.hpp"
#include "dormhub/storage.hpp"
#include "esp_log.h"
#include "esp_timer.h"

namespace dormhub::focus {
namespace {

constexpr char kTag[] = "focus";

const char* status_text(FocusStatus status) {
    constexpr const char* names[]{"idle", "running", "paused", "break"};
    const auto index = static_cast<unsigned>(status);
    return index < 4 ? names[index] : "unknown";
}

}  // namespace

esp_err_t configure(Preset preset, uint16_t work_minutes, uint16_t break_minutes,
                    const char* subject) {
    if (preset == Preset::kTwentyFiveFive) { work_minutes = 25; break_minutes = 5; }
    else if (preset == Preset::kFiftyTen) { work_minutes = 50; break_minutes = 10; }
    return Model::instance().configure_focus(work_minutes, break_minutes, subject);
}

esp_err_t toggle() {
    Model& model = Model::instance();
    FocusStatus before = FocusStatus::kIdle;
    if (model.lock() == ESP_OK) {
        before = model.state().focus.status;
        model.unlock();
    }
    const esp_err_t result = model.toggle_focus();
    if (result != ESP_OK) return result;
    FocusStatus after = before;
    if (model.lock() == ESP_OK) {
        after = model.state().focus.status;
        model.unlock();
    }
    ESP_LOGI(kTag, "timer %s -> %s", status_text(before), status_text(after));
    Event event{};
    event.type = EventType::kPomodoroUpdated;
    event.source = EventSource::kFocus;
    event.timestamp_us = esp_timer_get_time();
    (void)EventBus::instance().publish(event, 0);
    return ESP_OK;
}
esp_err_t complete() { return Model::instance().complete_focus(); }
esp_err_t abandon() { return Model::instance().stop_focus(); }
esp_err_t start_task(uint8_t task_id, uint16_t work_minutes, uint16_t break_minutes) {
    return Model::instance().start_task_focus(task_id, work_minutes, break_minutes);
}
esp_err_t confirm_task(bool completed) { return Model::instance().confirm_focus_task(completed); }

bool tick(uint32_t elapsed_seconds, time_t now, const std::tm& local) {
    const int32_t day_key = (local.tm_year + 1900) * 1000 + local.tm_yday;
    Model& model = Model::instance();
    FocusStatus before = FocusStatus::kIdle;
    if (model.lock() == ESP_OK) {
        before = model.state().focus.status;
        model.unlock();
    }
    const bool changed = model.tick_focus(elapsed_seconds, day_key);
    if (changed) {
        FocusState value{};
        if (model.lock() == ESP_OK) {
            value = model.state().focus;
            model.unlock();
        }
        if (before == FocusStatus::kRunning) {
            (void)storage::append_focus(now, value.today_focus_seconds,
                                        value.completed_cycles, value.subject);
        }
        Event event{};
        event.type = EventType::kPomodoroUpdated;
        event.source = EventSource::kFocus;
        event.timestamp_us = esp_timer_get_time();
        (void)EventBus::instance().publish(event, 0);
    }
    return changed;
}

}  // namespace dormhub::focus
