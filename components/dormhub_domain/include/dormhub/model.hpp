#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace dormhub {

constexpr size_t kMaxCourses = 96;
constexpr size_t kMaxCourseExceptions = 24;
constexpr size_t kMaxTasks = 32;
constexpr size_t kMaxAlarms = 16;
constexpr size_t kMaxDormItems = 24;
constexpr size_t kFocusHistoryDays = 7;

enum class WeekParity : uint8_t { kEvery, kOdd, kEven };
enum class CourseExceptionType : uint8_t { kCancelled, kReschedule, kMakeup };
enum class TaskType : uint8_t { kTodo, kHomework, kExam, kEvent };
enum class TaskStatus : uint8_t { kOpen, kCompleted, kCancelled };
enum class RepeatRule : uint8_t { kNone, kDaily, kWeekdays, kWeekly, kMonthly };
enum class AlarmType : uint8_t { kGeneral, kNap, kExam };
enum class FocusStatus : uint8_t { kIdle, kRunning, kPaused, kBreak };
enum class DormItemType : uint8_t {
    kDuty,
    kDormTask,
    kParcel,
    kPacking,
    kBirthday,
    kAnniversary,
    kHabit,
};

struct SemesterSettings {
    int64_t start_epoch;
    int64_t end_epoch;
    uint8_t total_weeks;
};

struct Course {
    char name[48];
    char room[24];
    char teacher[32];
    uint16_t start_minute;
    uint16_t end_minute;
    uint32_t week_mask;
    uint16_t remind_minutes;
    uint8_t weekday;
    WeekParity parity;
    uint8_t enabled;
    uint8_t id;
    uint8_t metadata_version;
    uint8_t reserved;
};

struct CourseException {
    int64_t date_epoch;
    char course_name[48];
    char room[24];
    uint16_t start_minute;
    uint16_t end_minute;
    uint8_t weekday;
    CourseExceptionType type;
    uint8_t enabled;
    uint8_t course_id;
};

struct TaskItem {
    char title[64];
    char description[128];
    char course[48];
    int64_t due_epoch;
    int64_t reminder_epoch;
    TaskType type;
    TaskStatus status;
    RepeatRule repeat;
    uint8_t priority;
    uint8_t completed;
    uint8_t reminder_fired;
    uint8_t metadata_version;
    uint8_t reserved;
};

struct AlarmItem {
    char title[48];
    int64_t one_shot_epoch;
    uint16_t minute_of_day;
    uint16_t snooze_minutes;
    uint8_t weekday_mask;
    AlarmType type;
    uint8_t enabled;
    uint8_t gradual_volume;
    uint8_t fired_latch;
};

struct FocusDay {
    int32_t day_key;
    uint32_t focus_seconds;
    uint16_t completed_cycles;
};

struct FocusState {
    char subject[48];
    uint16_t work_minutes;
    uint16_t break_minutes;
    uint32_t remaining_seconds;
    uint32_t today_focus_seconds;
    uint16_t completed_cycles;
    FocusStatus status;
    FocusStatus paused_phase;
    FocusDay history[kFocusHistoryDays];
};

struct DormItem {
    char title[64];
    int64_t due_epoch;
    DormItemType type;
    RepeatRule repeat;
    uint8_t completed;
};

struct DeviceSettings {
    char device_name[32];
    char wifi_ssid[33];
    char wifi_password[65];
    char web_password[33];
    uint16_t quiet_start_minute;
    uint16_t quiet_end_minute;
    uint16_t idle_timeout_seconds;
    uint16_t sleep_timeout_seconds;
    uint8_t volume_percent;
    uint8_t muted;
    uint8_t do_not_disturb;
    uint8_t softap_enabled;
};

struct ReaderState {
    char recent_path[128];
    uint32_t byte_offset;
};

struct PersistentState {
    uint32_t magic;
    uint16_t schema_version;
    uint16_t size;
    SemesterSettings semester;
    uint8_t course_count;
    uint8_t course_exception_count;
    uint8_t task_count;
    uint8_t alarm_count;
    uint8_t dorm_item_count;
    uint8_t reserved[3];
    Course courses[kMaxCourses];
    CourseException course_exceptions[kMaxCourseExceptions];
    TaskItem tasks[kMaxTasks];
    AlarmItem alarms[kMaxAlarms];
    FocusState focus;
    DormItem dorm_items[kMaxDormItems];
    DeviceSettings settings;
    ReaderState reader;
    uint32_t crc32;
};

// These records are persisted as a binary image. Reusing explicit padding for
// metadata must never silently change their legacy layout.
static_assert(sizeof(Course) == 120, "Course persistence layout changed");
static_assert(sizeof(CourseException) == 88, "CourseException persistence layout changed");
static_assert(sizeof(TaskItem) == 264, "TaskItem persistence layout changed");
static_assert(sizeof(FocusState) == 148, "FocusState persistence layout changed");
static_assert(sizeof(PersistentState) == 25656, "PersistentState layout changed");

class Model final {
public:
    static Model& instance();
    esp_err_t initialize();
    esp_err_t lock(uint32_t timeout_ms = 2000) const;
    void unlock() const;
    const PersistentState& state() const { return state_; }
    esp_err_t save();
    esp_err_t replace(const PersistentState& replacement);
    esp_err_t reset_defaults();

    int semester_week(time_t now) const;
    int next_course_index(const std::tm& local, time_t now) const;
    int next_task_index() const;
    esp_err_t add_course(const Course& course);
    esp_err_t update_course(size_t index, const Course& course);
    esp_err_t remove_course(size_t index);
    esp_err_t add_course_exception(const CourseException& exception);
    esp_err_t add_task(const TaskItem& task);
    esp_err_t update_task(size_t index, const TaskItem& task);
    esp_err_t remove_task(size_t index);
    esp_err_t toggle_next_task();
    esp_err_t add_alarm(const AlarmItem& alarm);
    esp_err_t update_alarm(size_t index, const AlarmItem& alarm);
    esp_err_t remove_alarm(size_t index);
    esp_err_t create_or_cancel_quick_alarm(time_t now);
    bool check_alarm(time_t now, const std::tm& local);
    bool check_task_reminder(time_t now, uint8_t& task_index);
    esp_err_t rearm_task_reminder(size_t index);
    esp_err_t snooze_active_alarm(time_t now);
    void dismiss_alarm();
    esp_err_t configure_focus(uint16_t work_minutes, uint16_t break_minutes,
                              const char* subject);
    esp_err_t toggle_focus();
    esp_err_t complete_focus();
    esp_err_t stop_focus();
    bool tick_focus(uint32_t elapsed_seconds, int32_t day_key = -1);
    esp_err_t add_dorm_item(const DormItem& item);
    esp_err_t toggle_dorm_item(size_t index);
    esp_err_t set_settings(const DeviceSettings& settings);
    esp_err_t set_reader_progress(const char* path, uint32_t byte_offset);

    // schema_version is a parameter so a stored image from the previous schema
    // can be validated before it is migrated.
    static bool validate(const PersistentState& state, uint16_t schema_version);

private:
    Model() = default;
    void load_defaults();
    void roll_focus_day(int32_t day_key);
    PersistentState state_{};
    int active_alarm_{-1};
    mutable StaticSemaphore_t mutex_storage_{};
    mutable SemaphoreHandle_t mutex_{nullptr};
};

}  // namespace dormhub
