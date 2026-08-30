#include "dormhub/model.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <new>

#include "esp_crc.h"
#include "esp_log.h"
#include "nvs.h"

namespace dormhub {
namespace {

constexpr char kTag[] = "model";
constexpr char kNamespace[] = "dormhub";
constexpr char kStateKey[] = "state_v3";
constexpr char kSchema2StateKey[] = "state_v2";
constexpr char kLegacyStateKey[] = "state_v1";
constexpr uint32_t kMagic = 0x44485542;  // DHUB
constexpr uint16_t kSchema = 3;
constexpr int64_t kDaySeconds = 24 * 60 * 60;

struct LegacyCourse {
    char name[24];
    char room[16];
    uint16_t start_minute;
    uint16_t end_minute;
    uint32_t week_mask;
    uint8_t weekday;
    uint8_t enabled;
};

struct LegacyTaskItem {
    char title[32];
    int64_t due_epoch;
    uint8_t completed;
    uint8_t priority;
};

struct LegacyAlarmItem {
    int64_t one_shot_epoch;
    uint16_t minute_of_day;
    uint8_t weekday_mask;
    uint8_t enabled;
    uint8_t fired_latch;
};

struct LegacyFocusState {
    uint16_t work_minutes;
    uint16_t break_minutes;
    uint32_t remaining_seconds;
    uint32_t today_focus_seconds;
    uint16_t completed_cycles;
    FocusStatus status;
};

struct LegacyPersistentState {
    uint32_t magic;
    uint16_t schema_version;
    uint16_t size;
    int64_t semester_start_epoch;
    uint8_t course_count;
    uint8_t task_count;
    uint8_t alarm_count;
    uint8_t reserved;
    LegacyCourse courses[10];
    LegacyTaskItem tasks[12];
    LegacyAlarmItem alarms[8];
    LegacyFocusState focus;
    uint32_t crc32;
};

// Exact schema-2 layout. The new class timetable needs more than the former
// 24-course capacity, so migration reads the old blob separately and keeps
// all non-course user data intact.
struct Schema2PersistentState {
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
    Course courses[24];
    CourseException course_exceptions[kMaxCourseExceptions];
    TaskItem tasks[kMaxTasks];
    AlarmItem alarms[kMaxAlarms];
    FocusState focus;
    DormItem dorm_items[kMaxDormItems];
    DeviceSettings settings;
    ReaderState reader;
    uint32_t crc32;
};

template <typename T>
uint32_t calculate_crc(const T& state) {
    return esp_crc32_le(0, reinterpret_cast<const uint8_t*>(&state),
                        offsetof(T, crc32));
}

void copy_text(char* destination, size_t size, const char* source) {
    if (destination == nullptr || size == 0) return;
    std::snprintf(destination, size, "%s", source == nullptr ? "" : source);
}

bool has_terminator(const char* value, size_t size) {
    return std::memchr(value, '\0', size) != nullptr;
}

bool correct_pdf_timetable(PersistentState& state) {
    if (state.course_count != 86) return false;
    struct Correction {
        uint8_t weekday;
        const char* previous;
        const char* corrected;
    };
    constexpr Correction corrections[]{
        {1, "无声自习", "班会"},
        {2, "班会", "活动课"},
        {4, "活动课", "大扫除"},
        {5, "大扫除", "校本课"},
    };
    bool changed = false;
    for (Course& course : state.courses) {
        if (course.start_minute != 1010) continue;
        for (const Correction& correction : corrections) {
            if (course.weekday == correction.weekday &&
                std::strcmp(course.name, correction.previous) == 0) {
                copy_text(course.name, sizeof(course.name), correction.corrected);
                changed = true;
                break;
            }
        }
    }
    return changed;
}

int64_t advance_repeat(int64_t epoch, RepeatRule repeat) {
    switch (repeat) {
        case RepeatRule::kDaily:
            return epoch + kDaySeconds;
        case RepeatRule::kWeekdays: {
            std::tm local{};
            time_t next = static_cast<time_t>(epoch + kDaySeconds);
            localtime_r(&next, &local);
            while (local.tm_wday == 0 || local.tm_wday == 6) {
                next += kDaySeconds;
                localtime_r(&next, &local);
            }
            return next;
        }
        case RepeatRule::kWeekly:
            return epoch + 7 * kDaySeconds;
        case RepeatRule::kMonthly: {
            std::tm local{};
            time_t value = static_cast<time_t>(epoch);
            localtime_r(&value, &local);
            ++local.tm_mon;
            return mktime(&local);
        }
        case RepeatRule::kNone:
        default:
            return epoch;
    }
}

bool load_blob(const char* key, void* destination, size_t expected_size) {
    nvs_handle_t handle = 0;
    if (nvs_open(kNamespace, NVS_READONLY, &handle) != ESP_OK) return false;
    size_t size = expected_size;
    const esp_err_t result = nvs_get_blob(handle, key, destination, &size);
    nvs_close(handle);
    return result == ESP_OK && size == expected_size;
}

class ModelGuard final {
public:
    explicit ModelGuard(const Model& model) : model_(model), result_(model.lock()) {}
    ~ModelGuard() { if (result_ == ESP_OK) model_.unlock(); }
    bool locked() const { return result_ == ESP_OK; }
    esp_err_t error() const { return result_; }
private:
    const Model& model_;
    esp_err_t result_;
};

}  // namespace

Model& Model::instance() {
    static Model model;
    return model;
}

void Model::load_defaults() {
    state_ = {};
    state_.magic = kMagic;
    state_.schema_version = kSchema;
    state_.size = sizeof(state_);
    state_.semester.start_epoch = 1788105600;  // 2026-08-31 local time
    state_.semester.end_epoch = 1798992000;    // 2027-01-04 local time
    state_.semester.total_weeks = 18;

    state_.course_count = 0;
    auto add_course = [this](uint8_t weekday, const char* name, uint16_t start,
                             uint16_t end) {
        if (state_.course_count >= kMaxCourses) return;
        Course& course = state_.courses[state_.course_count++];
        course = {};
        copy_text(course.name, sizeof(course.name), name);
        copy_text(course.room, sizeof(course.room), "高一12班");
        course.weekday = weekday;
        course.start_minute = start;
        course.end_minute = end;
        course.week_mask = 0x0003FFFF;
        course.remind_minutes = 10;
        course.parity = WeekParity::kEvery;
        course.enabled = 1;
    };
    constexpr uint16_t weekday_times[][2]{
        {410, 450}, {450, 490}, {500, 540}, {550, 590}, {630, 670}, {680, 720},
        {870, 910}, {920, 960}, {970, 1010}, {1010, 1060}, {1060, 1100}, {1110, 1150},
    };
    constexpr const char* weekday_subjects[5][12]{
        {"英语", "数学", "历史", "物理", "外语", "化学", "语文", "生物", "无声自习", "班会", "语文", "化学"},
        {"语文", "数学", "地理", "政治", "语文", "外语", "心/涯", "物理", "无声自习", "活动课", "地理", "生物"},
        {"英语", "语文", "历史", "化学", "外语", "数学", "美术", "音乐", "无声自习", "活动课", "历史", "政治"},
        {"语文", "物理", "数学", "语文", "地理", "外语", "政治", "化学", "体育", "大扫除", "物理", "英语"},
        {"英语", "数学", "语文", "物理", "生物", "外语", "体育", "体育", "校本课", "校本课", "数学", "数学"},
    };
    for (uint8_t day = 0; day < 5; ++day) {
        for (size_t slot = 0; slot < std::size(weekday_times); ++slot) {
            add_course(day + 1, weekday_subjects[day][slot], weekday_times[slot][0],
                       weekday_times[slot][1]);
        }
        add_course(day + 1, "食堂用餐", 1150, 1190);
        add_course(day + 1, "夜自习一", 1190, 1280);
        add_course(day + 1, "夜自习二", 1290, 1350);
    }
    constexpr uint16_t saturday_times[][2]{
        {410, 450}, {450, 490}, {500, 540}, {550, 590}, {610, 650}, {660, 700},
        {870, 910}, {920, 960}, {970, 1040}, {1060, 1100}, {1110, 1150},
    };
    constexpr const char* saturday_subjects[]{
        "语文", "物理", "生物", "语文", "政治", "英语", "数学", "地理",
        "无声自习", "化学", "历史",
    };
    for (size_t slot = 0; slot < std::size(saturday_times); ++slot) {
        add_course(6, saturday_subjects[slot], saturday_times[slot][0],
                   saturday_times[slot][1]);
    }

    state_.task_count = 4;
    constexpr const char* task_titles[]{"复习今日课堂笔记", "准备明日课程", "提交高数作业", "计算机系统考试"};
    constexpr TaskType task_types[]{TaskType::kTodo, TaskType::kTodo,
                                    TaskType::kHomework, TaskType::kExam};
    for (size_t i = 0; i < state_.task_count; ++i) {
        TaskItem& task = state_.tasks[i];
        copy_text(task.title, sizeof(task.title), task_titles[i]);
        task.type = task_types[i];
        task.status = TaskStatus::kOpen;
        task.priority = static_cast<uint8_t>(i < 2 ? 2 - i : 3);
    }
    copy_text(state_.tasks[2].course, sizeof(state_.tasks[2].course), "高等数学");
    copy_text(state_.tasks[3].course, sizeof(state_.tasks[3].course), "计算机系统");

    copy_text(state_.focus.subject, sizeof(state_.focus.subject), "自主学习");
    state_.focus.work_minutes = 25;
    state_.focus.break_minutes = 5;
    state_.focus.remaining_seconds = 25 * 60;
    state_.focus.status = FocusStatus::kIdle;

    state_.dorm_item_count = 3;
    copy_text(state_.dorm_items[0].title, sizeof(state_.dorm_items[0].title), "宿舍值日");
    state_.dorm_items[0].type = DormItemType::kDuty;
    state_.dorm_items[0].repeat = RepeatRule::kWeekly;
    copy_text(state_.dorm_items[1].title, sizeof(state_.dorm_items[1].title), "领取快递");
    state_.dorm_items[1].type = DormItemType::kParcel;
    copy_text(state_.dorm_items[2].title, sizeof(state_.dorm_items[2].title), "每日背单词");
    state_.dorm_items[2].type = DormItemType::kHabit;
    state_.dorm_items[2].repeat = RepeatRule::kDaily;

    copy_text(state_.settings.device_name, sizeof(state_.settings.device_name), "DormHub");
    copy_text(state_.settings.web_password, sizeof(state_.settings.web_password), "dormhub42");
    state_.settings.quiet_start_minute = 23 * 60;
    state_.settings.quiet_end_minute = 7 * 60;
    state_.settings.idle_timeout_seconds = 120;
    state_.settings.sleep_timeout_seconds = 900;
    state_.settings.volume_percent = 60;
    state_.settings.softap_enabled = 1;
    state_.crc32 = calculate_crc(state_);
}

bool Model::validate(const PersistentState& state) {
    if (state.magic != kMagic || state.schema_version != kSchema ||
        state.size != sizeof(state) || state.course_count > kMaxCourses ||
        state.course_exception_count > kMaxCourseExceptions ||
        state.task_count > kMaxTasks || state.alarm_count > kMaxAlarms ||
        state.dorm_item_count > kMaxDormItems || state.semester.total_weeks == 0 ||
        state.semester.total_weeks > 32 || state.semester.end_epoch <= state.semester.start_epoch ||
        state.settings.volume_percent > 100) {
        return false;
    }
    for (uint8_t i = 0; i < state.course_exception_count; ++i) {
        const CourseException& exception = state.course_exceptions[i];
        if (!has_terminator(exception.course_name, sizeof(exception.course_name)) ||
            !has_terminator(exception.room, sizeof(exception.room)) || exception.weekday > 6 ||
            static_cast<uint8_t>(exception.type) > 2 ||
            (exception.type != CourseExceptionType::kCancelled &&
             (exception.start_minute >= 1440 || exception.end_minute > 1440 ||
              exception.end_minute <= exception.start_minute))) return false;
    }
    for (uint8_t i = 0; i < state.course_count; ++i) {
        const Course& course = state.courses[i];
        if (!has_terminator(course.name, sizeof(course.name)) ||
            !has_terminator(course.room, sizeof(course.room)) ||
            !has_terminator(course.teacher, sizeof(course.teacher)) ||
            course.weekday > 6 || course.start_minute >= 1440 ||
            course.end_minute > 1440 || course.end_minute <= course.start_minute ||
            static_cast<uint8_t>(course.parity) > static_cast<uint8_t>(WeekParity::kEven)) {
            return false;
        }
    }
    for (uint8_t i = 0; i < state.task_count; ++i) {
        const TaskItem& task = state.tasks[i];
        if (!has_terminator(task.title, sizeof(task.title)) ||
            !has_terminator(task.description, sizeof(task.description)) ||
            !has_terminator(task.course, sizeof(task.course)) ||
            task.priority > 3 || static_cast<uint8_t>(task.type) > 3 ||
            static_cast<uint8_t>(task.status) > 2 || static_cast<uint8_t>(task.repeat) > 4) {
            return false;
        }
    }
    for (uint8_t i = 0; i < state.alarm_count; ++i) {
        const AlarmItem& alarm = state.alarms[i];
        if (!has_terminator(alarm.title, sizeof(alarm.title)) ||
            alarm.minute_of_day >= 1440 || alarm.snooze_minutes > 60 ||
            alarm.weekday_mask > 0x7f || static_cast<uint8_t>(alarm.type) > 2) {
            return false;
        }
    }
    if (!has_terminator(state.focus.subject, sizeof(state.focus.subject)) ||
        state.focus.work_minutes == 0 || state.focus.work_minutes > 180 ||
        state.focus.break_minutes == 0 || state.focus.break_minutes > 60 ||
        static_cast<uint8_t>(state.focus.status) > 3) return false;
    for (uint8_t i = 0; i < state.dorm_item_count; ++i) {
        const DormItem& item = state.dorm_items[i];
        if (!has_terminator(item.title, sizeof(item.title)) ||
            static_cast<uint8_t>(item.type) > static_cast<uint8_t>(DormItemType::kHabit) ||
            static_cast<uint8_t>(item.repeat) > static_cast<uint8_t>(RepeatRule::kMonthly)) return false;
    }
    const DeviceSettings& settings = state.settings;
    if (!has_terminator(settings.device_name, sizeof(settings.device_name)) ||
        !has_terminator(settings.wifi_ssid, sizeof(settings.wifi_ssid)) ||
        !has_terminator(settings.wifi_password, sizeof(settings.wifi_password)) ||
        !has_terminator(settings.web_password, sizeof(settings.web_password)) ||
        !has_terminator(state.reader.recent_path, sizeof(state.reader.recent_path)) ||
        settings.quiet_start_minute >= 1440 || settings.quiet_end_minute >= 1440 ||
        settings.idle_timeout_seconds == 0 ||
        settings.sleep_timeout_seconds < settings.idle_timeout_seconds) return false;
    return state.crc32 == calculate_crc(state);
}

esp_err_t Model::initialize() {
    if (mutex_ == nullptr) mutex_ = xSemaphoreCreateRecursiveMutexStatic(&mutex_storage_);
    if (mutex_ == nullptr) return ESP_ERR_NO_MEM;
    // PersistentState is much larger than ESP-IDF's main-task stack. Keep the
    // temporary NVS image on the heap so first boot and migration cannot
    // corrupt the scheduler/log locks before the application task starts.
    auto loaded = std::unique_ptr<PersistentState>(new (std::nothrow) PersistentState{});
    if (!loaded) return ESP_ERR_NO_MEM;
    if (load_blob(kStateKey, loaded.get(), sizeof(*loaded)) && validate(*loaded)) {
        state_ = *loaded;
        if (correct_pdf_timetable(state_)) {
            ESP_LOGI(kTag, "Corrected merged-column PDF timetable row in memory");
        }
        ESP_LOGI(kTag, "Persistent state restored: courses=%u tasks=%u alarms=%u tools=%u",
                 state_.course_count, state_.task_count, state_.alarm_count,
                 state_.dorm_item_count);
        return ESP_OK;
    }

    loaded.reset();

    auto schema2 = std::unique_ptr<Schema2PersistentState>(
        new (std::nothrow) Schema2PersistentState{});
    if (!schema2) return ESP_ERR_NO_MEM;
    const bool schema2_valid = load_blob(kSchema2StateKey, schema2.get(), sizeof(*schema2)) &&
                               schema2->magic == kMagic && schema2->schema_version == 2 &&
                               schema2->size == sizeof(*schema2) &&
                               schema2->crc32 == calculate_crc(*schema2);

    auto legacy = std::unique_ptr<LegacyPersistentState>(
        new (std::nothrow) LegacyPersistentState{});
    if (!legacy) return ESP_ERR_NO_MEM;
    const bool legacy_valid = !schema2_valid &&
                              load_blob(kLegacyStateKey, legacy.get(), sizeof(*legacy)) &&
                              legacy->magic == kMagic && legacy->schema_version == 1 &&
                              legacy->size == sizeof(*legacy) &&
                              legacy->crc32 == calculate_crc(*legacy);
    load_defaults();
    if (schema2_valid) {
        state_.semester = schema2->semester;
        state_.task_count = std::min<uint8_t>(schema2->task_count, kMaxTasks);
        std::copy_n(schema2->tasks, state_.task_count, state_.tasks);
        state_.alarm_count = std::min<uint8_t>(schema2->alarm_count, kMaxAlarms);
        std::copy_n(schema2->alarms, state_.alarm_count, state_.alarms);
        state_.focus = schema2->focus;
        state_.dorm_item_count = std::min<uint8_t>(schema2->dorm_item_count, kMaxDormItems);
        std::copy_n(schema2->dorm_items, state_.dorm_item_count, state_.dorm_items);
        state_.settings = schema2->settings;
        state_.reader = schema2->reader;
        ESP_LOGI(kTag,
                 "Migrated schema 2 to 3: installed Grade 1 Class 12 timetable; "
                 "preserved tasks, alarms, focus and settings");
    } else if (legacy_valid) {
        state_.semester.start_epoch = legacy->semester_start_epoch;
        state_.task_count = std::min<uint8_t>(legacy->task_count, kMaxTasks);
        for (uint8_t i = 0; i < state_.task_count; ++i) {
            const LegacyTaskItem& old = legacy->tasks[i];
            TaskItem& task = state_.tasks[i];
            copy_text(task.title, sizeof(task.title), old.title);
            task.due_epoch = old.due_epoch;
            task.priority = old.priority;
            task.completed = old.completed;
            task.status = old.completed ? TaskStatus::kCompleted : TaskStatus::kOpen;
            task.type = TaskType::kTodo;
        }
        state_.alarm_count = std::min<uint8_t>(legacy->alarm_count, kMaxAlarms);
        for (uint8_t i = 0; i < state_.alarm_count; ++i) {
            const LegacyAlarmItem& old = legacy->alarms[i];
            AlarmItem& alarm = state_.alarms[i];
            copy_text(alarm.title, sizeof(alarm.title), "闹钟");
            alarm.one_shot_epoch = old.one_shot_epoch;
            alarm.minute_of_day = old.minute_of_day;
            alarm.weekday_mask = old.weekday_mask;
            alarm.enabled = old.enabled;
            alarm.fired_latch = old.fired_latch;
            alarm.snooze_minutes = 5;
            alarm.gradual_volume = 1;
        }
        state_.focus.work_minutes = legacy->focus.work_minutes;
        state_.focus.break_minutes = legacy->focus.break_minutes;
        state_.focus.remaining_seconds = legacy->focus.remaining_seconds;
        state_.focus.today_focus_seconds = legacy->focus.today_focus_seconds;
        state_.focus.completed_cycles = legacy->focus.completed_cycles;
        state_.focus.status = legacy->focus.status;
        ESP_LOGI(kTag, "Migrated persistent data from schema 1 to schema 3");
    } else {
        ESP_LOGI(kTag, "Installed complete DormHub starter data");
    }
    return save();
}

esp_err_t Model::lock(uint32_t timeout_ms) const {
    if (mutex_ == nullptr) return ESP_ERR_INVALID_STATE;
    return xSemaphoreTakeRecursive(mutex_, pdMS_TO_TICKS(timeout_ms)) == pdTRUE
               ? ESP_OK
               : ESP_ERR_TIMEOUT;
}

void Model::unlock() const {
    if (mutex_ != nullptr) xSemaphoreGiveRecursive(mutex_);
}

esp_err_t Model::save() {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    state_.magic = kMagic;
    state_.schema_version = kSchema;
    state_.size = sizeof(state_);
    state_.crc32 = calculate_crc(state_);
    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(kNamespace, NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_blob(handle, kStateKey, &state_, sizeof(state_));
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result;
}

esp_err_t Model::replace(const PersistentState& replacement) {
    const esp_err_t lock_result = lock();
    if (lock_result != ESP_OK) return lock_result;
    PersistentState candidate = replacement;
    candidate.magic = kMagic;
    candidate.schema_version = kSchema;
    candidate.size = sizeof(candidate);
    candidate.crc32 = calculate_crc(candidate);
    if (!validate(candidate)) { unlock(); return ESP_ERR_INVALID_ARG; }
    const PersistentState previous = state_;
    state_ = candidate;
    const esp_err_t result = save();
    if (result != ESP_OK) state_ = previous;
    unlock();
    return result;
}

esp_err_t Model::reset_defaults() {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    load_defaults();
    return save();
}

int Model::semester_week(time_t now) const {
    if (now < state_.semester.start_epoch) return 1;
    const int week = static_cast<int>((now - state_.semester.start_epoch) / (7 * kDaySeconds)) + 1;
    return std::clamp(week, 1, std::max(1, static_cast<int>(state_.semester.total_weeks)));
}

int Model::next_course_index(const std::tm& local, time_t now) const {
    const int week = semester_week(now);
    int best = -1;
    int best_delta = 8 * 24 * 60;
    const int current_minute = local.tm_hour * 60 + local.tm_min;
    for (uint8_t i = 0; i < state_.course_count; ++i) {
        const Course& course = state_.courses[i];
        int day_delta = static_cast<int>(course.weekday) - local.tm_wday;
        if (day_delta < 0 || (day_delta == 0 && course.end_minute <= current_minute)) day_delta += 7;
        const int course_week = std::min(32, week + ((local.tm_wday + day_delta) >= 7 ? 1 : 0));
        const bool parity_match = course.parity == WeekParity::kEvery ||
                                  (course.parity == WeekParity::kOdd && (course_week & 1) != 0) ||
                                  (course.parity == WeekParity::kEven && (course_week & 1) == 0);
        if (course.enabled == 0 || !parity_match ||
            (course.week_mask & (1UL << (course_week - 1))) == 0) continue;
        const int delta = day_delta * 1440 + static_cast<int>(course.start_minute) - current_minute;
        if (delta < best_delta) {
            best_delta = delta;
            best = i;
        }
    }
    return best;
}

int Model::next_task_index() const {
    int best = -1;
    for (uint8_t i = 0; i < state_.task_count; ++i) {
        const TaskItem& task = state_.tasks[i];
        if (task.status != TaskStatus::kOpen || task.completed != 0) continue;
        if (best < 0 || task.priority > state_.tasks[best].priority ||
            (task.priority == state_.tasks[best].priority && task.due_epoch > 0 &&
             (state_.tasks[best].due_epoch == 0 || task.due_epoch < state_.tasks[best].due_epoch))) {
            best = i;
        }
    }
    return best;
}

esp_err_t Model::add_course(const Course& course) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (state_.course_count >= kMaxCourses) return ESP_ERR_NO_MEM;
    state_.courses[state_.course_count++] = course;
    return save();
}

esp_err_t Model::update_course(size_t index, const Course& course) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (index >= state_.course_count) return ESP_ERR_NOT_FOUND;
    state_.courses[index] = course;
    return save();
}

esp_err_t Model::remove_course(size_t index) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (index >= state_.course_count) return ESP_ERR_NOT_FOUND;
    for (size_t i = index + 1; i < state_.course_count; ++i) state_.courses[i - 1] = state_.courses[i];
    --state_.course_count;
    state_.courses[state_.course_count] = {};
    return save();
}

esp_err_t Model::add_course_exception(const CourseException& exception) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (state_.course_exception_count >= kMaxCourseExceptions) return ESP_ERR_NO_MEM;
    state_.course_exceptions[state_.course_exception_count++] = exception;
    return save();
}

esp_err_t Model::add_task(const TaskItem& task) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (state_.task_count >= kMaxTasks) return ESP_ERR_NO_MEM;
    state_.tasks[state_.task_count++] = task;
    return save();
}

esp_err_t Model::update_task(size_t index, const TaskItem& task) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (index >= state_.task_count) return ESP_ERR_NOT_FOUND;
    state_.tasks[index] = task;
    return save();
}

esp_err_t Model::remove_task(size_t index) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (index >= state_.task_count) return ESP_ERR_NOT_FOUND;
    for (size_t i = index + 1; i < state_.task_count; ++i) state_.tasks[i - 1] = state_.tasks[i];
    --state_.task_count;
    state_.tasks[state_.task_count] = {};
    return save();
}

esp_err_t Model::toggle_next_task() {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    const int index = next_task_index();
    if (index < 0) return ESP_ERR_NOT_FOUND;
    TaskItem& task = state_.tasks[index];
    if (task.repeat != RepeatRule::kNone && task.due_epoch > 0) {
        task.due_epoch = advance_repeat(task.due_epoch, task.repeat);
        if (task.reminder_epoch > 0) task.reminder_epoch = advance_repeat(task.reminder_epoch, task.repeat);
    } else {
        task.completed = 1;
        task.status = TaskStatus::kCompleted;
    }
    return save();
}

esp_err_t Model::add_alarm(const AlarmItem& alarm) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (state_.alarm_count >= kMaxAlarms) return ESP_ERR_NO_MEM;
    state_.alarms[state_.alarm_count++] = alarm;
    return save();
}

esp_err_t Model::update_alarm(size_t index, const AlarmItem& alarm) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (index >= state_.alarm_count) return ESP_ERR_NOT_FOUND;
    state_.alarms[index] = alarm;
    return save();
}

esp_err_t Model::remove_alarm(size_t index) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (index >= state_.alarm_count) return ESP_ERR_NOT_FOUND;
    for (size_t i = index + 1; i < state_.alarm_count; ++i) state_.alarms[i - 1] = state_.alarms[i];
    --state_.alarm_count;
    state_.alarms[state_.alarm_count] = {};
    return save();
}

esp_err_t Model::create_or_cancel_quick_alarm(time_t now) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    int quick = -1;
    for (uint8_t i = 0; i < state_.alarm_count; ++i) {
        if (std::strcmp(state_.alarms[i].title, "快速闹钟") == 0) { quick = i; break; }
    }
    if (quick >= 0 && state_.alarms[quick].enabled != 0 &&
        state_.alarms[quick].one_shot_epoch > now) {
        state_.alarms[quick].enabled = 0;
        return save();
    }
    if (quick < 0) {
        if (state_.alarm_count >= kMaxAlarms) return ESP_ERR_NO_MEM;
        quick = state_.alarm_count++;
    }
    AlarmItem& alarm = state_.alarms[quick];
    alarm = {};
    copy_text(alarm.title, sizeof(alarm.title), "快速闹钟");
    alarm.one_shot_epoch = now + 60;
    alarm.snooze_minutes = 5;
    alarm.gradual_volume = 1;
    alarm.enabled = 1;
    return save();
}

bool Model::check_alarm(time_t now, const std::tm& local) {
    ModelGuard guard(*this);
    if (!guard.locked()) return false;
    for (uint8_t i = 0; i < state_.alarm_count; ++i) {
        AlarmItem& alarm = state_.alarms[i];
        if (alarm.enabled == 0) continue;
        bool due = alarm.one_shot_epoch > 0 && now >= alarm.one_shot_epoch;
        if (alarm.weekday_mask != 0) {
            const int minute = local.tm_hour * 60 + local.tm_min;
            due = (alarm.weekday_mask & (1U << local.tm_wday)) != 0 &&
                  minute == alarm.minute_of_day && alarm.fired_latch == 0;
            if (minute != alarm.minute_of_day) alarm.fired_latch = 0;
        }
        if (due) {
            active_alarm_ = i;
            alarm.fired_latch = 1;
            if (alarm.one_shot_epoch > 0) alarm.enabled = 0;
            (void)save();
            return true;
        }
    }
    return false;
}

esp_err_t Model::snooze_active_alarm(time_t now) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (active_alarm_ < 0 || active_alarm_ >= state_.alarm_count) return ESP_ERR_NOT_FOUND;
    AlarmItem& alarm = state_.alarms[active_alarm_];
    alarm.one_shot_epoch = now + std::max<uint16_t>(1, alarm.snooze_minutes) * 60;
    alarm.enabled = 1;
    alarm.fired_latch = 0;
    active_alarm_ = -1;
    return save();
}

void Model::dismiss_alarm() {
    ModelGuard guard(*this);
    if (guard.locked()) active_alarm_ = -1;
}

esp_err_t Model::configure_focus(uint16_t work_minutes, uint16_t break_minutes,
                                 const char* subject) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (work_minutes == 0 || work_minutes > 180 || break_minutes == 0 || break_minutes > 60) {
        return ESP_ERR_INVALID_ARG;
    }
    state_.focus.work_minutes = work_minutes;
    state_.focus.break_minutes = break_minutes;
    state_.focus.remaining_seconds = work_minutes * 60;
    state_.focus.status = FocusStatus::kIdle;
    paused_focus_phase_ = FocusStatus::kRunning;
    copy_text(state_.focus.subject, sizeof(state_.focus.subject), subject);
    return save();
}

esp_err_t Model::toggle_focus() {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    FocusState& focus = state_.focus;
    if (focus.status == FocusStatus::kIdle) {
        focus.status = FocusStatus::kRunning;
        focus.remaining_seconds = focus.work_minutes * 60;
    } else if (focus.status == FocusStatus::kRunning || focus.status == FocusStatus::kBreak) {
        paused_focus_phase_ = focus.status;
        focus.status = FocusStatus::kPaused;
    } else {
        focus.status = paused_focus_phase_;
    }
    return save();
}

esp_err_t Model::complete_focus() {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    FocusState& focus = state_.focus;
    if (focus.status != FocusStatus::kRunning && focus.status != FocusStatus::kPaused) {
        return ESP_ERR_INVALID_STATE;
    }
    ++focus.completed_cycles;
    focus.status = FocusStatus::kBreak;
    focus.remaining_seconds = focus.break_minutes * 60;
    return save();
}

esp_err_t Model::stop_focus() {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    FocusState& focus = state_.focus;
    focus.status = FocusStatus::kIdle;
    paused_focus_phase_ = FocusStatus::kRunning;
    focus.remaining_seconds = focus.work_minutes * 60;
    return save();
}

void Model::roll_focus_day(int32_t day_key) {
    if (day_key < 0 || state_.focus.history[0].day_key == day_key) return;
    for (size_t i = kFocusHistoryDays - 1; i > 0; --i) {
        state_.focus.history[i] = state_.focus.history[i - 1];
    }
    state_.focus.history[0] = {day_key, 0, 0};
    state_.focus.today_focus_seconds = 0;
    state_.focus.completed_cycles = 0;
}

bool Model::tick_focus(uint32_t elapsed_seconds, int32_t day_key) {
    ModelGuard guard(*this);
    if (!guard.locked()) return false;
    roll_focus_day(day_key);
    FocusState& focus = state_.focus;
    if (focus.status != FocusStatus::kRunning && focus.status != FocusStatus::kBreak) return false;
    if (focus.status == FocusStatus::kRunning) {
        focus.today_focus_seconds += elapsed_seconds;
        focus.history[0].focus_seconds += elapsed_seconds;
    }
    if (focus.remaining_seconds > elapsed_seconds) {
        focus.remaining_seconds -= elapsed_seconds;
        return false;
    }
    if (focus.status == FocusStatus::kRunning) {
        ++focus.completed_cycles;
        ++focus.history[0].completed_cycles;
        focus.status = FocusStatus::kBreak;
        focus.remaining_seconds = focus.break_minutes * 60;
    } else {
        focus.status = FocusStatus::kRunning;
        focus.remaining_seconds = focus.work_minutes * 60;
    }
    (void)save();
    return true;
}

esp_err_t Model::add_dorm_item(const DormItem& item) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (state_.dorm_item_count >= kMaxDormItems) return ESP_ERR_NO_MEM;
    state_.dorm_items[state_.dorm_item_count++] = item;
    return save();
}

esp_err_t Model::toggle_dorm_item(size_t index) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (index >= state_.dorm_item_count) return ESP_ERR_NOT_FOUND;
    DormItem& item = state_.dorm_items[index];
    if (item.repeat != RepeatRule::kNone && item.due_epoch > 0) {
        item.due_epoch = advance_repeat(item.due_epoch, item.repeat);
        item.completed = 0;
    } else {
        item.completed ^= 1U;
    }
    return save();
}

esp_err_t Model::set_settings(const DeviceSettings& settings) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (settings.volume_percent > 100 || settings.quiet_start_minute >= 1440 ||
        settings.quiet_end_minute >= 1440) return ESP_ERR_INVALID_ARG;
    state_.settings = settings;
    return save();
}

esp_err_t Model::set_reader_progress(const char* path, uint32_t byte_offset) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (path == nullptr) return ESP_ERR_INVALID_ARG;
    copy_text(state_.reader.recent_path, sizeof(state_.reader.recent_path), path);
    state_.reader.byte_offset = byte_offset;
    return save();
}

}  // namespace dormhub
