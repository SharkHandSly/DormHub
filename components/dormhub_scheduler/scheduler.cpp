#include "dormhub/scheduler.hpp"

#include "dormhub/academic.hpp"
#include "dormhub/event.hpp"
#include "dormhub/event_bus.hpp"
#include "dormhub/model.hpp"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

namespace dormhub::scheduler {
namespace {
bool s_ringing;
bool s_reminding;
time_t s_last_course_start;
}

esp_err_t initialize() {
    s_ringing = false;
    s_reminding = false;
    s_last_course_start = 0;
    return ESP_OK;
}

bool tick(time_t now, const std::tm& local) {
    if (Model::instance().check_alarm(now, local)) {
        s_ringing = true;
        s_reminding = false;
        Event event{};
        event.type = EventType::kAlarmTriggered;
        event.source = EventSource::kScheduler;
        event.timestamp_us = esp_timer_get_time();
        (void)EventBus::instance().publish(event, 0);
        return true;
    }
    if (s_ringing || s_reminding) return false;

    const academic::CourseOccurrence course = academic::next_course(now, local);
    if (academic::course_reminder_due(course) && course.start_epoch != s_last_course_start) {
        Event event{};
        event.type = EventType::kCourseReminder;
        event.source = EventSource::kScheduler;
        event.flags = course.course.id;
        event.timestamp_us = esp_timer_get_time();
        if (EventBus::instance().publish(event, pdMS_TO_TICKS(100)) == ESP_OK) {
            s_last_course_start = course.start_epoch;
            s_reminding = true;
            return false;
        }
    }

    uint8_t task_index = 0;
    if (Model::instance().check_task_reminder(now, task_index)) {
        Event event{};
        event.type = EventType::kTaskReminder;
        event.source = EventSource::kScheduler;
        event.flags = task_index;
        event.timestamp_us = esp_timer_get_time();
        if (EventBus::instance().publish(event, pdMS_TO_TICKS(100)) == ESP_OK) {
            s_reminding = true;
        } else {
            // The persistent latch was set before publishing. Re-arm it so a
            // temporarily full event queue cannot permanently lose a reminder.
            (void)Model::instance().rearm_task_reminder(task_index);
        }
    }
    return false;
}

esp_err_t snooze(time_t now) {
    const esp_err_t result = Model::instance().snooze_active_alarm(now);
    if (result == ESP_OK) s_ringing = false;
    return result;
}

void dismiss() { Model::instance().dismiss_alarm(); s_ringing = false; }
bool ringing() { return s_ringing; }
void dismiss_reminder() { s_reminding = false; }
bool reminder_active() { return s_reminding; }

}  // namespace dormhub::scheduler
