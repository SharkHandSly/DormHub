#pragma once

#include <cstdint>
#include <ctime>

#include "esp_err.h"

namespace dormhub::ui {

enum class Page : uint8_t { kHome, kTimetable, kTasks, kAlarm, kFocus, kCount };

struct DashboardState {
    std::tm local_time;
    bool time_valid;
    int semester_week;
    int32_t temperature_centi_c;
    uint32_t humidity_centi_percent;
    bool environment_valid;
    uint16_t battery_mv;
    uint8_t battery_percent;
    bool battery_valid;
    bool sd_online;
    char course_name[24];
    char course_room[16];
    uint16_t course_start_minute;
    bool course_valid;
    char schedule_name[24];
    char schedule_room[16];
    uint16_t schedule_start_minute;
    uint8_t schedule_weekday;
    uint8_t schedule_position;
    uint8_t schedule_count;
    char task_title[32];
    uint8_t open_tasks;
    bool quick_alarm_enabled;
    int64_t quick_alarm_epoch;
    uint32_t focus_remaining_seconds;
    uint32_t focus_today_seconds;
    uint16_t focus_cycles;
    uint8_t focus_status;
    bool alarm_ringing;
    Page page;
};

esp_err_t initialize();
esp_err_t update(const DashboardState& state);

}  // namespace dormhub::ui
