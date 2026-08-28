#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>

#include "esp_err.h"

namespace dormhub {

constexpr size_t kMaxCourses = 10;
constexpr size_t kMaxTasks = 12;
constexpr size_t kMaxAlarms = 8;

struct Course {
    char name[24];
    char room[16];
    uint16_t start_minute;
    uint16_t end_minute;
    uint32_t week_mask;
    uint8_t weekday;
    uint8_t enabled;
};

struct TaskItem {
    char title[32];
    int64_t due_epoch;
    uint8_t completed;
    uint8_t priority;
};

struct AlarmItem {
    int64_t one_shot_epoch;
    uint16_t minute_of_day;
    uint8_t weekday_mask;
    uint8_t enabled;
    uint8_t fired_latch;
};

enum class FocusStatus : uint8_t { kIdle, kRunning, kPaused, kBreak };

struct FocusState {
    uint16_t work_minutes;
    uint16_t break_minutes;
    uint32_t remaining_seconds;
    uint32_t today_focus_seconds;
    uint16_t completed_cycles;
    FocusStatus status;
};

struct PersistentState {
    uint32_t magic;
    uint16_t schema_version;
    uint16_t size;
    int64_t semester_start_epoch;
    uint8_t course_count;
    uint8_t task_count;
    uint8_t alarm_count;
    uint8_t reserved;
    Course courses[kMaxCourses];
    TaskItem tasks[kMaxTasks];
    AlarmItem alarms[kMaxAlarms];
    FocusState focus;
    uint32_t crc32;
};

class Model final {
public:
    static Model& instance();
    esp_err_t initialize();
    const PersistentState& state() const { return state_; }
    esp_err_t save();

    int semester_week(time_t now) const;
    int next_course_index(const std::tm& local, time_t now) const;
    int next_task_index() const;
    esp_err_t toggle_next_task();
    esp_err_t create_or_cancel_quick_alarm(time_t now);
    bool check_alarm(time_t now, const std::tm& local);
    void dismiss_alarm();
    esp_err_t toggle_focus();
    esp_err_t stop_focus();
    bool tick_focus(uint32_t elapsed_seconds);

private:
    Model() = default;
    void load_defaults();
    PersistentState state_{};
    int active_alarm_{-1};
};

}  // namespace dormhub
