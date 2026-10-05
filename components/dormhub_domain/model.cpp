#include "dormhub/model.hpp"
#include "dormhub/domain_logic.hpp"
#include "dormhub/focus_recovery.hpp"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <new>
#include <unistd.h>

#include "esp_crc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs.h"

namespace dormhub {
namespace {

constexpr char kTag[] = "model";
constexpr char kNamespace[] = "dormhub";
constexpr char kStateKey[] = "state_v3";
constexpr char kSchema2StateKey[] = "state_v2";
constexpr char kLegacyStateKey[] = "state_v1";
constexpr char kStateFile[] = "/flash/config/state-v5.bin";
constexpr char kStateTemporaryFile[] = "/flash/config/state-v5.bin.tmp";
constexpr char kStateBackupFile[] = "/flash/config/state-v5.bin.bak";
constexpr uint32_t kMagic = 0x44485542;  // DHUB
constexpr uint16_t kSchema = 5;
constexpr int64_t kDaySeconds = 24 * 60 * 60;
constexpr int64_t kLastTaskEpoch = 4102444800LL;  // same 2100 bound as management/import
constexpr uint8_t kMetadataVersion = 1;
FocusDay& subject_focus_day(PersistentState& state, int32_t day_key);

struct HeapStateDeleter {
    void operator()(PersistentState* state) const { heap_caps_free(state); }
};

using HeapState = std::unique_ptr<PersistentState, HeapStateDeleter>;

HeapState allocate_state() {
    void* storage = heap_caps_malloc(sizeof(PersistentState), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (storage == nullptr) storage = heap_caps_malloc(sizeof(PersistentState), MALLOC_CAP_8BIT);
    return HeapState(static_cast<PersistentState*>(storage));
}

template <typename T>
bool read_state_file(const char* path, T* state) {
    FILE* file = std::fopen(path, "rb");
    if (file == nullptr) return false;
    const bool complete = std::fread(state, 1, sizeof(*state), file) == sizeof(*state) &&
                          std::fgetc(file) == EOF;
    std::fclose(file);
    return complete;
}

esp_err_t write_state_blob(const PersistentState& state) {
    (void)unlink(kStateTemporaryFile);
    FILE* file = std::fopen(kStateTemporaryFile, "wb");
    if (file == nullptr) return ESP_FAIL;
    bool complete = std::fwrite(&state, 1, sizeof(state), file) == sizeof(state);
    if (complete) complete = std::fflush(file) == 0;
    if (complete) (void)fsync(fileno(file));
    if (std::fclose(file) != 0) complete = false;
    if (!complete) {
        (void)unlink(kStateTemporaryFile);
        return ESP_FAIL;
    }

    (void)unlink(kStateBackupFile);
    const bool had_previous = rename(kStateFile, kStateBackupFile) == 0;
    if (!had_previous && errno != ENOENT) {
        (void)unlink(kStateTemporaryFile);
        return ESP_FAIL;
    }
    if (rename(kStateTemporaryFile, kStateFile) != 0) {
        if (had_previous) (void)rename(kStateBackupFile, kStateFile);
        (void)unlink(kStateTemporaryFile);
        return ESP_FAIL;
    }
    if (had_previous) (void)unlink(kStateBackupFile);
    return ESP_OK;
}

void erase_legacy_nvs_states() {
    nvs_handle_t handle = 0;
    if (nvs_open(kNamespace, NVS_READWRITE, &handle) != ESP_OK) return;
    bool changed = false;
    for (const char* key : {kStateKey, kSchema2StateKey, kLegacyStateKey}) {
        const esp_err_t result = nvs_erase_key(handle, key);
        changed = changed || result == ESP_OK;
    }
    if (changed && nvs_commit(handle) != ESP_OK) {
        ESP_LOGW(kTag, "Could not reclaim legacy NVS state entries");
    }
    nvs_close(handle);
}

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

struct FocusStateV4 {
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

// Exact historical image: TaskItem and AlarmItem keep their old record size.
struct PersistentStateV4 {
    uint32_t magic;
    uint16_t schema_version;
    uint16_t size;
    SemesterSettings semester;
    uint8_t course_count, course_exception_count, task_count, alarm_count, dorm_item_count;
    uint8_t reserved[3];
    Course courses[kMaxCourses];
    CourseException course_exceptions[kMaxCourseExceptions];
    TaskItem tasks[kMaxTasks];
    AlarmItem alarms[kMaxAlarms];
    FocusStateV4 focus;
    DormItem dorm_items[kMaxDormItems];
    DeviceSettings settings;
    ReaderState reader;
    uint32_t crc32;
};
static_assert(sizeof(FocusStateV4) == 148, "Legacy focus image changed");
static_assert(sizeof(PersistentStateV4) == 25656, "Legacy image changed");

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
    FocusStateV4 focus;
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

void restore_legacy_focus(FocusState& focus, const FocusStateV4& old) {
    focus = {};
    std::memcpy(&focus, &old, sizeof(old));
}

bool upgrade_previous(const PersistentStateV4& old, PersistentState& state) {
    if (old.magic != kMagic || (old.schema_version != 3 && old.schema_version != 4) ||
        old.size != sizeof(old) || old.crc32 != calculate_crc(old) ||
        old.course_count > kMaxCourses || old.course_exception_count > kMaxCourseExceptions ||
        old.task_count > kMaxTasks || old.alarm_count > kMaxAlarms ||
        old.dorm_item_count > kMaxDormItems) return false;
    state = {};
    std::memcpy(&state, &old, offsetof(PersistentStateV4, focus));
    restore_legacy_focus(state.focus, old.focus);
    std::copy_n(old.dorm_items, kMaxDormItems, state.dorm_items);
    state.settings = old.settings;
    state.reader = old.reader;
    for (uint8_t i = 0; i < state.task_count; ++i) state.tasks[i].id = 0;
    for (uint8_t i = 0; i < state.alarm_count; ++i) state.alarms[i].id = 0;
    return true;
}

void add_timetable_course(PersistentState& state, uint8_t weekday, const char* name,
                          uint16_t start, uint16_t end,
                          WeekParity parity = WeekParity::kEvery) {
    if (state.course_count >= kMaxCourses) return;
    Course& course = state.courses[state.course_count++];
    course = {};
    copy_text(course.name, sizeof(course.name), name);
    // No room data in the source sheet; the Web UI can fill it per course.
    course.weekday = weekday;
    course.start_minute = start;
    course.end_minute = end;
    course.week_mask = 0x0003FFFF;
    course.remind_minutes = 10;
    course.parity = parity;
    course.enabled = 1;
}

// Grade 1 Class 12 timetable and bell schedule. The device renders the period
// times and the subjects in the same grid, so both live here and every schema
// that changes the timetable replaces the courses as one unit.
void install_timetable(PersistentState& state) {
    state.course_count = 0;
    state.course_exception_count = 0;
    constexpr uint16_t period_times[][2]{
        {440, 480},    //  1  07:20-08:00
        {490, 530},    //  2  08:10-08:50
        {540, 585},    //  3  09:00-09:45
        {585, 620},    //  4  09:45-10:20 (back-to-back, this sheet has no break here)
        {620, 665},    //  5  10:20-11:05
        {675, 720},    //  6  11:15-12:00
        {880, 925},    //  7  14:40-15:25
        {940, 985},    //  8  15:40-16:25
        {995, 1040},   //  9  16:35-17:20
        {1040, 1065},  // 10  17:20-17:45
        {1065, 1110},  // 11  17:45-18:30
    };
    constexpr const char* weekday_subjects[5][11]{
        {"语文", "语文", "英语", "数学", "政治", "无声自习", "地理", "历史", "物理", "班会", "政治自习"},
        {"英语", "英语", "数学", "数学", "生物", "体育", "化学", "物理", "语文", "语文", "历史自习"},
        {"语文", "语文", "物理", "化学", "数学", "历史", "英语", "生物", "政治", "无声自习", "英语自习"},
        {"英语", "英语", "语文", "地理", "物理", "化学", "音乐", "生物", "社团课", "数学", "生物自习"},
        {"数学", "数学", "化学", "无声自习", "体育", "政治", "语文", "历史", "英语", "英语", "数学自习"},
    };
    // Thursday period 7 alternates with the teaching week.
    constexpr uint8_t kAlternatingDay = 3;
    constexpr uint8_t kAlternatingSlot = 6;
    for (uint8_t day = 0; day < 5; ++day) {
        for (size_t slot = 0; slot < std::size(period_times); ++slot) {
            const uint16_t start = period_times[slot][0];
            const uint16_t end = period_times[slot][1];
            if (day == kAlternatingDay && slot == kAlternatingSlot) {
                add_timetable_course(state, day + 1, "音乐", start, end, WeekParity::kOdd);
                add_timetable_course(state, day + 1, "美术", start, end, WeekParity::kEven);
                continue;
            }
            add_timetable_course(state, day + 1, weekday_subjects[day][slot], start, end);
        }
        add_timetable_course(state, day + 1, "用餐", 1110, 1165);
        add_timetable_course(state, day + 1, "晚自习", 1165, 1350);
    }
    // Saturday shares the weekday bell schedule but stops after period 10.
    constexpr const char* saturday_subjects[]{
        "数学", "历史", "英语", "地理", "物理", "化学", "语文", "生物", "政治", "化学",
    };
    for (size_t slot = 0; slot < std::size(saturday_subjects); ++slot) {
        add_timetable_course(state, 6, saturday_subjects[slot], period_times[slot][0],
                             period_times[slot][1]);
    }
}

uint8_t allocate_record_id(PersistentState& state, bool task) {
    uint8_t& next = task ? state.next_task_id : state.next_alarm_id;
    for (unsigned attempt = 0; attempt < 255; ++attempt) {
        if (++next == 0) ++next;
        bool used = false;
        if (task) {
            used = next == state.focus.task_id || next == state.focus.pending_task_id;
            for (uint8_t i = 0; i < state.task_count; ++i) used = used || state.tasks[i].id == next;
            for (const TaskCompletion& undo : state.task_completions)
                used = used || (undo.valid && undo.task_id == next);
        } else {
            for (uint8_t i = 0; i < state.alarm_count; ++i) used = used || state.alarms[i].id == next;
        }
        if (!used) return next;
    }
    return 0;
}

void fix_seeded_timetable(PersistentState& state) {
    int thursday = -1, friday_odd = -1, friday_even = -1;
    for (uint8_t i = 0; i < state.course_count; ++i) {
        const Course& course = state.courses[i];
        if (course.start_minute != 880 || course.end_minute != 925 ||
            course.week_mask != 0x0003FFFF || course.remind_minutes != 10 ||
            course.enabled != 1 || course.teacher[0] != '\0' ||
            (course.room[0] != '\0' && std::strcmp(course.room, "高一12班") != 0)) continue;
        if (course.weekday == 4 && course.parity == WeekParity::kEvery &&
            std::strcmp(course.name, "音乐") == 0) thursday = i;
        if (course.weekday == 5 && course.parity == WeekParity::kOdd &&
            std::strcmp(course.name, "音乐") == 0) friday_odd = i;
        if (course.weekday == 5 && course.parity == WeekParity::kEven &&
            std::strcmp(course.name, "美术") == 0) friday_even = i;
    }
    // Require the entire historical seed signature, leaving custom entries alone.
    if (thursday < 0 || friday_odd < 0 || friday_even < 0) return;
    state.courses[thursday].parity = WeekParity::kOdd;
    state.courses[friday_even].weekday = 4;
    copy_text(state.courses[friday_odd].name, sizeof(Course::name), "语文");
    state.courses[friday_odd].parity = WeekParity::kEvery;
}

bool normalize_metadata(PersistentState& state) {
    bool changed = false;
    // Earlier seeds wrote the class name into every course's room field, which
    // the UI then rendered as "教室 高一12班". Clear that exact value so a room
    // only shows once one is actually set for the course.
    constexpr char kLegacySeededClass[] = "高一12班";
    const bool legacy = state.reserved[0] != kMetadataVersion;
    bool used_ids[kMaxCourses + 1]{};
    uint8_t next_id = 1;
    for (uint8_t i = 0; i < state.course_count; ++i) {
        Course& course = state.courses[i];
        if (legacy || course.id == 0 || course.id > kMaxCourses || used_ids[course.id]) {
            while (next_id <= kMaxCourses && used_ids[next_id]) ++next_id;
            course.id = next_id <= kMaxCourses ? next_id : static_cast<uint8_t>(i + 1);
            changed = true;
        }
        used_ids[course.id] = true;
        if (std::strcmp(course.room, kLegacySeededClass) == 0) {
            course.room[0] = '\0';
            changed = true;
        }
        if (course.metadata_version != kMetadataVersion || course.reserved != 0) changed = true;
        course.metadata_version = kMetadataVersion;
        course.reserved = 0;
    }
    for (uint8_t i = 0; i < state.course_exception_count; ++i) {
        CourseException& exception = state.course_exceptions[i];
        bool course_id_exists = exception.course_id == 0;
        for (uint8_t j = 0; j < state.course_count && !course_id_exists; ++j) {
            course_id_exists = state.courses[j].id == exception.course_id;
        }
        if (legacy || exception.course_id > kMaxCourses || !course_id_exists ||
            (exception.course_id == 0 &&
             exception.type != CourseExceptionType::kMakeup)) {
            exception.course_id = 0;
            if (exception.type != CourseExceptionType::kMakeup) {
                for (uint8_t j = 0; j < state.course_count; ++j) {
                    const Course& course = state.courses[j];
                    if (course.weekday == exception.weekday &&
                        std::strcmp(course.name, exception.course_name) == 0) {
                        exception.course_id = course.id;
                        break;
                    }
                }
            }
            changed = true;
        }
    }
    bool task_ids[256]{};
    for (uint8_t i = 0; i < state.task_count; ++i) {
        TaskItem& task = state.tasks[i];
        if (legacy || task.metadata_version != kMetadataVersion) {
            task.reminder_fired = 0;
            changed = true;
        }
        if (task.id == 0 || task_ids[task.id]) {
            task.id = allocate_record_id(state, true);
            changed = true;
        }
        task_ids[task.id] = true;
        if (task.metadata_version != kMetadataVersion) changed = true;
        task.metadata_version = kMetadataVersion;
        if (state.task_completions[i].valid && state.task_completions[i].task_id != task.id) {
            state.task_completions[i] = {};
            changed = true;
        }
    }
    bool alarm_ids[256]{};
    for (uint8_t i = 0; i < state.alarm_count; ++i) {
        AlarmItem& alarm = state.alarms[i];
        if (alarm.id == 0 || alarm_ids[alarm.id]) {
            alarm.id = allocate_record_id(state, false);
            changed = true;
        }
        alarm_ids[alarm.id] = true;
    }
    bool task_exists = state.focus.task_id == 0, pending_exists = state.focus.pending_task_id == 0;
    for (uint8_t i = 0; i < state.task_count; ++i) {
        task_exists = task_exists || state.tasks[i].id == state.focus.task_id;
        pending_exists = pending_exists || state.tasks[i].id == state.focus.pending_task_id;
    }
    if (!task_exists) { state.focus.task_id = 0; changed = true; }
    if (!pending_exists) {
        state.focus.pending_task_id = 0;
        state.focus.pending_task_due_epoch = 0;
        changed = true;
    }
    bool rule_ids[256]{};
    for (uint8_t i = 0; i < state.calendar_rule_count; ++i) {
        CalendarRule& rule = state.calendar_rules[i];
        if (rule.id == 0 || rule_ids[rule.id]) {
            for (unsigned id = 1; id < 256; ++id) {
                bool used = false;
                for (uint8_t j = 0; j < state.calendar_rule_count; ++j)
                    used = used || state.calendar_rules[j].id == id;
                if (!used) { rule.id = static_cast<uint8_t>(id); break; }
            }
            changed = true;
        }
        rule_ids[rule.id] = true;
    }
    if (legacy || (state.focus.paused_phase != FocusStatus::kRunning &&
                   state.focus.paused_phase != FocusStatus::kBreak)) {
        state.focus.paused_phase = state.focus.status == FocusStatus::kBreak
                                       ? FocusStatus::kBreak : FocusStatus::kRunning;
        changed = true;
    }
    if (state.reserved[0] != kMetadataVersion || state.reserved[1] != 0 ||
        state.reserved[2] != 0) changed = true;
    state.reserved[0] = kMetadataVersion;
    state.reserved[1] = 0;
    state.reserved[2] = 0;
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
            // Clamp before shifting. Handing mktime() a day that the target
            // month does not have makes it normalise forward, so a task due on
            // the 31st would drift a few days every month it repeated.
            const logic::CivilDate shifted = logic::add_months_clamped(
                {local.tm_year + 1900, local.tm_mon + 1, local.tm_mday}, 1);
            local.tm_year = shifted.year - 1900;
            local.tm_mon = shifted.month - 1;
            local.tm_mday = shifted.day;
            return mktime(&local);
        }
        case RepeatRule::kNone:
        default:
            return epoch;
    }
}

esp_err_t change_task_completion(PersistentState& state, size_t index, bool completed) {
    TaskItem& task = state.tasks[index];
    TaskCompletion& undo = state.task_completions[index];
    if (!completed) {
        if (undo.valid && undo.task_id == task.id) {
            task.due_epoch = undo.due_epoch;
            task.reminder_epoch = undo.reminder_epoch;
            task.reminder_fired = undo.reminder_fired;
            task.status = undo.status;
            task.completed = undo.completed;
            undo = {};
        } else {
            task.status = TaskStatus::kOpen;
            task.completed = 0;
        }
    } else if (task.status == TaskStatus::kOpen) {
        int64_t next_due = task.due_epoch;
        int64_t next_reminder = task.reminder_epoch;
        if (task.repeat != RepeatRule::kNone && task.due_epoch > 0) {
            if (task.due_epoch > kLastTaskEpoch || task.reminder_epoch < 0 ||
                task.reminder_epoch > kLastTaskEpoch) return ESP_ERR_INVALID_ARG;
            next_due = advance_repeat(task.due_epoch, task.repeat);
            if (next_due <= task.due_epoch || next_due > kLastTaskEpoch) return ESP_ERR_INVALID_ARG;
            const int64_t shift = next_due - task.due_epoch;
            if (task.reminder_epoch > 0) {
                if (task.reminder_epoch > kLastTaskEpoch - shift) return ESP_ERR_INVALID_ARG;
                next_reminder += shift;
            }
        }
        undo = {task.due_epoch, task.reminder_epoch, task.id, 1, task.reminder_fired, task.status, task.completed};
        if (task.repeat != RepeatRule::kNone && task.due_epoch > 0) {
            task.due_epoch = next_due;
            task.reminder_epoch = next_reminder;
            task.reminder_fired = 0;
        } else {
            task.completed = 1;
            task.status = TaskStatus::kCompleted;
        }
        if (state.focus.task_id == task.id) state.focus.task_id = 0;
    }
    return ESP_OK;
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

    install_timetable(state_);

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
    state_.focus.paused_phase = FocusStatus::kRunning;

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
    (void)normalize_metadata(state_);
    state_.crc32 = calculate_crc(state_);
}

bool Model::validate(const PersistentState& state, uint16_t schema_version) {
    if (state.magic != kMagic || state.schema_version != schema_version ||
        state.size != sizeof(state) || state.course_count > kMaxCourses ||
        state.course_exception_count > kMaxCourseExceptions ||
        state.task_count > kMaxTasks || state.alarm_count > kMaxAlarms ||
        state.dorm_item_count > kMaxDormItems || state.calendar_rule_count > kMaxCalendarRules ||
        state.subject_focus_count > kMaxFocusSubjects || state.semester.total_weeks == 0 ||
        state.semester.total_weeks > 32 || state.semester.end_epoch <= state.semester.start_epoch ||
        state.settings.volume_percent > 100) {
        return false;
    }
    for (uint8_t i = 0; i < state.course_exception_count; ++i) {
        const CourseException& exception = state.course_exceptions[i];
        if (!has_terminator(exception.course_name, sizeof(exception.course_name)) ||
            !has_terminator(exception.room, sizeof(exception.room)) ||
            !course_exception_in_range(exception)) return false;
    }
    for (uint8_t i = 0; i < state.course_count; ++i) {
        const Course& course = state.courses[i];
        if (!has_terminator(course.name, sizeof(course.name)) ||
            !has_terminator(course.room, sizeof(course.room)) ||
            !has_terminator(course.teacher, sizeof(course.teacher)) ||
            !course_in_range(course)) {
            return false;
        }
    }
    for (uint8_t i = 0; i < state.task_count; ++i) {
        const TaskItem& task = state.tasks[i];
        if (!has_terminator(task.title, sizeof(task.title)) ||
            !has_terminator(task.description, sizeof(task.description)) ||
            !has_terminator(task.course, sizeof(task.course)) ||
            !task_in_range(task) || task.id == 0) {
            return false;
        }
        for (uint8_t j = 0; j < i; ++j) if (state.tasks[j].id == task.id) return false;
        const TaskCompletion& undo = state.task_completions[i];
        if (undo.valid && (undo.task_id != task.id || static_cast<uint8_t>(undo.status) > 2))
            return false;
    }
    for (uint8_t i = 0; i < state.alarm_count; ++i) {
        const AlarmItem& alarm = state.alarms[i];
        if (!has_terminator(alarm.title, sizeof(alarm.title)) || !alarm_in_range(alarm) || alarm.id == 0) {
            return false;
        }
        for (uint8_t j = 0; j < i; ++j) if (state.alarms[j].id == alarm.id) return false;
    }
    for (uint8_t i = 0; i < state.calendar_rule_count; ++i) {
        if (!calendar_rule_in_range(state.calendar_rules[i]) || state.calendar_rules[i].id == 0)
            return false;
        for (uint8_t j = 0; j < i; ++j)
            if (state.calendar_rules[i].id == state.calendar_rules[j].id) return false;
    }
    for (uint8_t i = 0; i < state.subject_focus_count; ++i)
        if (!has_terminator(state.subject_focus[i].subject, sizeof(FocusSubjectStats::subject))) return false;
    if (!has_terminator(state.focus.subject, sizeof(state.focus.subject)) ||
        !focus_duration_in_range(state.focus.work_minutes, state.focus.break_minutes) ||
        static_cast<uint8_t>(state.focus.status) > 3 ||
        (state.reserved[0] == kMetadataVersion &&
         state.focus.paused_phase != FocusStatus::kRunning &&
         state.focus.paused_phase != FocusStatus::kBreak)) return false;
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
    const char* recovered_path = nullptr;
    for (const char* path : {kStateFile, kStateTemporaryFile, kStateBackupFile}) {
        if (read_state_file(path, loaded.get()) && validate(*loaded, kSchema)) {
            recovered_path = path;
            break;
        }
    }
    if (recovered_path != nullptr) {
        state_ = *loaded;
        const bool metadata_changed = normalize_metadata(state_);
        const bool focus_changed = pause_restored_focus(state_.focus);
        if (std::strcmp(recovered_path, kStateFile) != 0 || metadata_changed ||
            focus_changed) {
            // Install the in-memory validated copy through the same atomic path.
            // This avoids deleting the only good temporary/backup copy before a
            // replacement is durable.
            const esp_err_t recovery_result = save();
            if (recovery_result != ESP_OK) return recovery_result;
        } else {
            (void)unlink(kStateTemporaryFile);
            (void)unlink(kStateBackupFile);
        }
        erase_legacy_nvs_states();
        ESP_LOGI(kTag, "Persistent state restored from wear-levelled flash: courses=%u tasks=%u alarms=%u tools=%u",
                 state_.course_count, state_.task_count, state_.alarm_count,
                 state_.dorm_item_count);
        return ESP_OK;
    }

    // Read the exact old image; never reinterpret a schema-5 structure as an
    // older layout, and preserve customized courses as well as other user data.
    auto previous = std::unique_ptr<PersistentStateV4>(new (std::nothrow) PersistentStateV4{});
    if (!previous) return ESP_ERR_NO_MEM;
    bool previous_valid = false;
    for (const char* path : {"/flash/config/state-v4.bin", "/flash/config/state-v4.bin.tmp",
                             "/flash/config/state-v4.bin.bak", "/flash/config/state-v3.bin",
                             "/flash/config/state-v3.bin.tmp", "/flash/config/state-v3.bin.bak"}) {
        if (read_state_file(path, previous.get()) &&
            upgrade_previous(*previous, *loaded)) {
            previous_valid = true;
            break;
        }
    }
    if (!previous_valid) {
        previous_valid = load_blob(kStateKey, previous.get(), sizeof(*previous)) &&
                        upgrade_previous(*previous, *loaded);
    }
    if (previous_valid) {
        state_ = *loaded;
        fix_seeded_timetable(state_);
        (void)normalize_metadata(state_);
        (void)pause_restored_focus(state_.focus);
        const esp_err_t migration_result = save();
        if (migration_result != ESP_OK) return migration_result;
        for (const char* path : {"/flash/config/state-v4.bin", "/flash/config/state-v4.bin.tmp",
                                 "/flash/config/state-v4.bin.bak", "/flash/config/state-v3.bin",
                                 "/flash/config/state-v3.bin.tmp", "/flash/config/state-v3.bin.bak"})
            (void)unlink(path);
        erase_legacy_nvs_states();
        ESP_LOGI(kTag,
                 "Migrated schema 3/4 to 5; preserved customized timetable and user data (courses=%u tasks=%u)",
                 state_.course_count, state_.task_count);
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
        restore_legacy_focus(state_.focus, schema2->focus);
        state_.dorm_item_count = std::min<uint8_t>(schema2->dorm_item_count, kMaxDormItems);
        std::copy_n(schema2->dorm_items, state_.dorm_item_count, state_.dorm_items);
        state_.settings = schema2->settings;
        state_.reader = schema2->reader;
        for (uint8_t i = 0; i < state_.task_count; ++i) state_.tasks[i].id = 0;
        for (uint8_t i = 0; i < state_.alarm_count; ++i) state_.alarms[i].id = 0;
        ESP_LOGI(kTag,
                 "Migrated schema 2 to 4: installed the current timetable; "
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
        ESP_LOGI(kTag, "Migrated persistent data from schema 1 to schema 4");
    } else {
        ESP_LOGI(kTag, "Installed complete DormHub starter data");
    }
    (void)normalize_metadata(state_);
    (void)pause_restored_focus(state_.focus);
    const esp_err_t result = save();
    if (result == ESP_OK) erase_legacy_nvs_states();
    return result;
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
    // Normalize on every write. The function is idempotent, and funneling it
    // through here means a new write path cannot forget it: previously only 4
    // of the 20 mutators called it, so records could reach flash carrying
    // unassigned ids or stale metadata flags.
    (void)normalize_metadata(state_);
    state_.crc32 = calculate_crc(state_);
    // Every write funnels through here, but not every caller normalizes or
    // range-checks what it stores: the web alarm form, for one, passes the
    // snooze and weekday values straight through. Refusing to persist an
    // invalid record is the only place that closes all of those paths at once.
    // Without it the bad record reaches flash, the next boot rejects the whole
    // state file and falls back to defaults, losing every task, alarm and
    // focus statistic the device held.
    if (!validate(state_, kSchema)) {
        ESP_LOGE(kTag, "refusing to persist invalid state; keeping the previous image");
        return ESP_ERR_INVALID_ARG;
    }
    const esp_err_t result = write_state_blob(state_);
    if (result != ESP_OK) {
        HeapState committed = allocate_state();
        if (committed && read_state_file(kStateFile, committed.get()) &&
            validate(*committed, kSchema)) {
            state_ = *committed;
            active_alarm_ = -1;
        }
    }
    return result;
}

esp_err_t Model::replace(const PersistentState& replacement, bool preserve_runtime) {
    const esp_err_t lock_result = lock();
    if (lock_result != ESP_OK) return lock_result;
    HeapState candidate = allocate_state();
    if (!candidate) {
        unlock();
        return ESP_ERR_NO_MEM;
    }
    *candidate = replacement;
    (void)normalize_metadata(*candidate);
    const size_t password_length = strnlen(candidate->settings.web_password,
                                           sizeof(candidate->settings.web_password));
    if (password_length < 12 &&
        (password_length != 9 ||
         std::memcmp(candidate->settings.web_password, "dormhub42", 10) != 0)) {
        unlock();
        return ESP_ERR_INVALID_ARG;
    }
    candidate->magic = kMagic;
    candidate->schema_version = kSchema;
    candidate->size = sizeof(*candidate);
    candidate->crc32 = calculate_crc(*candidate);
    if (!validate(*candidate, kSchema)) {
        unlock();
        return ESP_ERR_INVALID_ARG;
    }
    const esp_err_t result = write_state_blob(*candidate);
    if (result == ESP_OK) {
        state_ = *candidate;
        if (!preserve_runtime) active_alarm_ = -1;
    }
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
    return logic::semester_week(now, state_.semester.start_epoch, state_.semester.end_epoch,
                                state_.semester.total_weeks);
}

int Model::next_course_index(const std::tm& local, time_t now) const {
    const int week = semester_week(now);
    if (week == 0) return -1;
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
    (void)normalize_metadata(state_);
    return save();
}

esp_err_t Model::update_course(size_t index, const Course& course) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (index >= state_.course_count) return ESP_ERR_NOT_FOUND;
    const uint8_t stable_id = state_.courses[index].id;
    state_.courses[index] = course;
    state_.courses[index].id = stable_id;
    state_.courses[index].metadata_version = kMetadataVersion;
    return save();
}

esp_err_t Model::remove_course(size_t index) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (index >= state_.course_count) return ESP_ERR_NOT_FOUND;
    const uint8_t removed_id = state_.courses[index].id;
    char removed_name[sizeof(Course::name)]{};
    copy_text(removed_name, sizeof(removed_name), state_.courses[index].name);
    for (size_t i = index + 1; i < state_.course_count; ++i) state_.courses[i - 1] = state_.courses[i];
    --state_.course_count;
    state_.courses[state_.course_count] = {};
    for (size_t i = 0; i < state_.course_exception_count;) {
        const CourseException& exception = state_.course_exceptions[i];
        const bool belongs_to_removed = exception.course_id == removed_id ||
            (exception.course_id == 0 &&
             std::strcmp(exception.course_name, removed_name) == 0);
        if (!belongs_to_removed) {
            ++i;
            continue;
        }
        for (size_t j = i + 1; j < state_.course_exception_count; ++j) {
            state_.course_exceptions[j - 1] = state_.course_exceptions[j];
        }
        --state_.course_exception_count;
        state_.course_exceptions[state_.course_exception_count] = {};
    }
    return save();
}

esp_err_t Model::add_course_exception(const CourseException& exception) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (state_.course_exception_count >= kMaxCourseExceptions) return ESP_ERR_NO_MEM;
    state_.course_exceptions[state_.course_exception_count++] = exception;
    (void)normalize_metadata(state_);
    return save();
}

esp_err_t Model::add_task(const TaskItem& task) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (state_.task_count >= kMaxTasks) return ESP_ERR_NO_MEM;
    if (!task_in_range(task) || !has_terminator(task.title, sizeof(task.title)) ||
        !has_terminator(task.description, sizeof(task.description)) ||
        !has_terminator(task.course, sizeof(task.course))) return ESP_ERR_INVALID_ARG;
    const uint8_t id = allocate_record_id(state_, true);
    if (id == 0) return ESP_ERR_NO_MEM;
    state_.task_completions[state_.task_count] = {};
    state_.tasks[state_.task_count] = task;
    state_.tasks[state_.task_count++].id = id;
    (void)normalize_metadata(state_);
    return save();
}

esp_err_t Model::update_task(size_t index, const TaskItem& task) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (index >= state_.task_count) return ESP_ERR_NOT_FOUND;
    if (!task_in_range(task) || !has_terminator(task.title, sizeof(task.title)) ||
        !has_terminator(task.description, sizeof(task.description)) ||
        !has_terminator(task.course, sizeof(task.course))) return ESP_ERR_INVALID_ARG;
    const TaskItem previous = state_.tasks[index];
    state_.tasks[index] = task;
    state_.tasks[index].id = previous.id;
    state_.tasks[index].metadata_version = kMetadataVersion;
    state_.tasks[index].completed = task.status == TaskStatus::kCompleted;
    if (task.reminder_epoch == previous.reminder_epoch) state_.tasks[index].reminder_fired = previous.reminder_fired;
    else state_.tasks[index].reminder_fired = 0;
    if (task.due_epoch != previous.due_epoch || task.reminder_epoch != previous.reminder_epoch ||
        task.repeat != previous.repeat || task.status != previous.status) state_.task_completions[index] = {};
    // Editing the deadline keeps the same assignment linked to this session.
    // A completion elsewhere clears task_id, so its old confirmation cannot
    // be retargeted to the next recurring occurrence by a subsequent edit.
    if (task.due_epoch != previous.due_epoch && state_.focus.task_id == previous.id) {
        state_.focus.task_due_epoch = task.due_epoch;
        if (state_.focus.pending_task_id == previous.id)
            state_.focus.pending_task_due_epoch = task.due_epoch;
    }
    (void)normalize_metadata(state_);
    return save();
}

esp_err_t Model::remove_task(size_t index) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (index >= state_.task_count) return ESP_ERR_NOT_FOUND;
    const uint8_t id = state_.tasks[index].id;
    if (state_.focus.task_id == id) state_.focus.task_id = 0;
    if (state_.focus.pending_task_id == id) {
        state_.focus.pending_task_id = 0;
        if (state_.focus.status == FocusStatus::kPaused && state_.focus.paused_phase == FocusStatus::kBreak)
            state_.focus.status = FocusStatus::kBreak;
    }
    for (size_t i = index + 1; i < state_.task_count; ++i) {
        state_.tasks[i - 1] = state_.tasks[i];
        state_.task_completions[i - 1] = state_.task_completions[i];
    }
    --state_.task_count;
    state_.tasks[state_.task_count] = {};
    state_.task_completions[state_.task_count] = {};
    return save();
}

esp_err_t Model::toggle_next_task() {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    const int index = next_task_index();
    if (index < 0) return ESP_ERR_NOT_FOUND;
    return set_task_completed(state_.tasks[index].id, true);
}

int Model::task_index_by_id(uint8_t id) const {
    if (id == 0) return -1;
    for (uint8_t i = 0; i < state_.task_count; ++i) if (state_.tasks[i].id == id) return i;
    return -1;
}

int Model::alarm_index_by_id(uint8_t id) const {
    if (id == 0) return -1;
    for (uint8_t i = 0; i < state_.alarm_count; ++i) if (state_.alarms[i].id == id) return i;
    return -1;
}

esp_err_t Model::set_task_completed(uint8_t id, bool completed) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    const int index = task_index_by_id(id);
    if (index < 0) return ESP_ERR_NOT_FOUND;
    const esp_err_t result = change_task_completion(state_, index, completed);
    if (result != ESP_OK) return result;
    return save();
}

// Bounds come from alarm_in_range() in model.hpp; validate() also requires a
// terminated title, which is a string-safety property rather than a range.
bool alarm_fields_valid(const AlarmItem& alarm) {
    return has_terminator(alarm.title, sizeof(alarm.title)) && alarm_in_range(alarm);
}

esp_err_t Model::add_alarm(const AlarmItem& alarm) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (!alarm_fields_valid(alarm)) return ESP_ERR_INVALID_ARG;
    if (state_.alarm_count >= kMaxAlarms) return ESP_ERR_NO_MEM;
    const uint8_t id = allocate_record_id(state_, false);
    if (id == 0) return ESP_ERR_NO_MEM;
    state_.alarms[state_.alarm_count] = alarm;
    state_.alarms[state_.alarm_count++].id = id;
    return save();
}

esp_err_t Model::update_alarm(size_t index, const AlarmItem& alarm) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (!alarm_fields_valid(alarm)) return ESP_ERR_INVALID_ARG;
    if (index >= state_.alarm_count) return ESP_ERR_NOT_FOUND;
    const uint8_t id = state_.alarms[index].id;
    state_.alarms[index] = alarm;
    state_.alarms[index].id = id;
    return save();
}

esp_err_t Model::remove_alarm(size_t index) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (index >= state_.alarm_count) return ESP_ERR_NOT_FOUND;
    if (active_alarm_ == static_cast<int>(index)) active_alarm_ = -1;
    else if (active_alarm_ > static_cast<int>(index)) --active_alarm_;
    for (size_t i = index + 1; i < state_.alarm_count; ++i) state_.alarms[i - 1] = state_.alarms[i];
    --state_.alarm_count;
    state_.alarms[state_.alarm_count] = {};
    return save();
}

esp_err_t Model::add_calendar_rule(const CalendarRule& rule) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (!calendar_rule_in_range(rule)) return ESP_ERR_INVALID_ARG;
    if (state_.calendar_rule_count >= kMaxCalendarRules) return ESP_ERR_NO_MEM;
    state_.calendar_rules[state_.calendar_rule_count] = rule;
    state_.calendar_rules[state_.calendar_rule_count++].id = 0;
    return save();
}

esp_err_t Model::update_calendar_rule(size_t index, const CalendarRule& rule) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (index >= state_.calendar_rule_count) return ESP_ERR_NOT_FOUND;
    if (!calendar_rule_in_range(rule)) return ESP_ERR_INVALID_ARG;
    const uint8_t id = state_.calendar_rules[index].id;
    state_.calendar_rules[index] = rule;
    state_.calendar_rules[index].id = id;
    return save();
}

esp_err_t Model::remove_calendar_rule(size_t index) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (index >= state_.calendar_rule_count) return ESP_ERR_NOT_FOUND;
    for (size_t i = index + 1; i < state_.calendar_rule_count; ++i)
        state_.calendar_rules[i - 1] = state_.calendar_rules[i];
    state_.calendar_rules[--state_.calendar_rule_count] = {};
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
        const bool scheduled_once = alarm.one_shot_epoch > 0;
        bool due = scheduled_once && now >= alarm.one_shot_epoch;
        if (scheduled_once && !due) continue;
        if (!scheduled_once && alarm.weekday_mask != 0) {
            const int minute = local.tm_hour * 60 + local.tm_min;
            due = (alarm.weekday_mask & (1U << local.tm_wday)) != 0 &&
                  minute == alarm.minute_of_day && alarm.fired_latch == 0;
            if (minute != alarm.minute_of_day) alarm.fired_latch = 0;
        }
        if (due) {
            active_alarm_ = i;
            alarm.fired_latch = 1;
            if (scheduled_once) {
                alarm.one_shot_epoch = 0;
                if (alarm.weekday_mask == 0) alarm.enabled = 0;
            }
            if (save() != ESP_OK) {
                active_alarm_ = -1;
                return false;
            }
            return true;
        }
    }
    return false;
}

bool Model::check_task_reminder(time_t now, uint8_t& task_index) {
    ModelGuard guard(*this);
    if (!guard.locked()) return false;
    for (uint8_t i = 0; i < state_.task_count; ++i) {
        TaskItem& task = state_.tasks[i];
        if (!logic::task_reminder_due(now, task.reminder_epoch,
                                      task.status == TaskStatus::kOpen,
                                      task.completed != 0, task.reminder_fired != 0)) {
            continue;
        }
        task.reminder_fired = 1;
        if (save() != ESP_OK) return false;
        task_index = i;
        return true;
    }
    return false;
}

esp_err_t Model::rearm_task_reminder(size_t index) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (index >= state_.task_count) return ESP_ERR_NOT_FOUND;
    state_.tasks[index].reminder_fired = 0;
    return save();
}

esp_err_t Model::snooze_active_alarm(time_t now) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (active_alarm_ < 0 || active_alarm_ >= state_.alarm_count) return ESP_ERR_NOT_FOUND;
    AlarmItem& alarm = state_.alarms[active_alarm_];
    alarm.one_shot_epoch = now + std::max<uint16_t>(1, alarm.snooze_minutes) * 60;
    alarm.enabled = 1;
    alarm.fired_latch = 1;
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
    if (state_.focus.status != FocusStatus::kIdle || state_.focus.pending_task_id != 0)
        return ESP_ERR_INVALID_STATE;
    if (!focus_duration_in_range(work_minutes, break_minutes) || subject == nullptr ||
        std::strlen(subject) >= sizeof(FocusState::subject)) {
        return ESP_ERR_INVALID_ARG;
    }
    state_.focus.work_minutes = work_minutes;
    state_.focus.break_minutes = break_minutes;
    state_.focus.remaining_seconds = work_minutes * 60;
    state_.focus.status = FocusStatus::kIdle;
    state_.focus.paused_phase = FocusStatus::kRunning;
    state_.focus.task_id = 0;
    copy_text(state_.focus.subject, sizeof(state_.focus.subject), subject);
    return save();
}

esp_err_t Model::start_focus(uint16_t work_minutes, uint16_t break_minutes, const char* subject) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    if (state_.focus.status != FocusStatus::kIdle || state_.focus.pending_task_id != 0)
        return ESP_ERR_INVALID_STATE;
    if (!focus_duration_in_range(work_minutes, break_minutes) || subject == nullptr ||
        std::strlen(subject) >= sizeof(FocusState::subject)) return ESP_ERR_INVALID_ARG;
    FocusState& focus = state_.focus;
    focus.work_minutes = work_minutes;
    focus.break_minutes = break_minutes;
    focus.remaining_seconds = work_minutes * 60;
    focus.status = FocusStatus::kRunning;
    focus.paused_phase = FocusStatus::kRunning;
    focus.task_id = 0;
    copy_text(focus.subject, sizeof(focus.subject), subject);
    return save();
}

esp_err_t Model::start_task_focus(uint8_t task_id, uint16_t work_minutes, uint16_t break_minutes) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    const int index = task_index_by_id(task_id);
    if (index < 0) return ESP_ERR_NOT_FOUND;
    const TaskItem& task = state_.tasks[index];
    if (task.status != TaskStatus::kOpen) return ESP_ERR_INVALID_STATE;
    if (state_.focus.status != FocusStatus::kIdle || state_.focus.pending_task_id != 0)
        return ESP_ERR_INVALID_STATE;
    if (!focus_duration_in_range(work_minutes, break_minutes)) return ESP_ERR_INVALID_ARG;
    FocusState& focus = state_.focus;
    focus.work_minutes = work_minutes;
    focus.break_minutes = break_minutes;
    focus.remaining_seconds = work_minutes * 60;
    focus.status = FocusStatus::kRunning;
    focus.paused_phase = FocusStatus::kRunning;
    focus.task_id = task_id;
    focus.task_due_epoch = task.due_epoch;
    copy_text(focus.subject, sizeof(focus.subject), task.course[0] ? task.course : "自主学习");
    return save();
}

esp_err_t Model::confirm_focus_task(bool completed) {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    FocusState& focus = state_.focus;
    if (focus.pending_task_id == 0) return ESP_ERR_INVALID_STATE;
    const int index = task_index_by_id(focus.pending_task_id);
    if (completed && index >= 0 && state_.tasks[index].status == TaskStatus::kOpen &&
        state_.tasks[index].due_epoch == focus.pending_task_due_epoch) {
        const esp_err_t result = change_task_completion(state_, index, true);
        if (result != ESP_OK) return result;
    }
    if (completed) focus.task_id = 0;
    focus.pending_task_id = 0;
    focus.pending_task_due_epoch = 0;
    if (focus.status == FocusStatus::kPaused && focus.paused_phase == FocusStatus::kBreak)
        focus.status = FocusStatus::kBreak;
    return save();
}

esp_err_t Model::toggle_focus() {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    FocusState& focus = state_.focus;
    if (focus.pending_task_id != 0) return ESP_ERR_INVALID_STATE;
    if (focus.status == FocusStatus::kIdle) {
        focus.status = FocusStatus::kRunning;
        focus.remaining_seconds = focus.work_minutes * 60;
    } else if (focus.status == FocusStatus::kRunning || focus.status == FocusStatus::kBreak) {
        focus.paused_phase = focus.status;
        focus.status = FocusStatus::kPaused;
    } else {
        focus.status = focus.paused_phase;
    }
    return save();
}

esp_err_t Model::complete_focus() {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    FocusState& focus = state_.focus;
    if (focus.status != FocusStatus::kRunning &&
        (focus.status != FocusStatus::kPaused || focus.paused_phase != FocusStatus::kRunning)) {
        return ESP_ERR_INVALID_STATE;
    }
    ++focus.completed_cycles;
    ++focus.history[0].completed_cycles;
    ++subject_focus_day(state_, focus.history[0].day_key).completed_cycles;
    focus.status = FocusStatus::kBreak;
    focus.paused_phase = FocusStatus::kBreak;
    focus.remaining_seconds = focus.break_minutes * 60;
    if (focus.task_id != 0) {
        focus.pending_task_id = focus.task_id;
        focus.pending_task_due_epoch = focus.task_due_epoch;
        focus.status = FocusStatus::kPaused;
    }
    return save();
}

esp_err_t Model::stop_focus() {
    ModelGuard guard(*this);
    if (!guard.locked()) return guard.error();
    FocusState& focus = state_.focus;
    focus.status = FocusStatus::kIdle;
    focus.paused_phase = FocusStatus::kRunning;
    focus.remaining_seconds = focus.work_minutes * 60;
    focus.task_id = 0;
    return save();
}

namespace {
time_t focus_day_epoch(int32_t day_key) {
    std::tm local{};
    local.tm_year = day_key / 1000 - 1900;
    local.tm_mon = 0;
    local.tm_mday = day_key % 1000 + 1;
    return mktime(&local);
}

void roll_history(FocusDay* history, int32_t day_key) {
    if (day_key < 0 || history[0].day_key == day_key) return;
    const time_t current = focus_day_epoch(day_key);
    for (size_t i = kFocusHistoryDays - 1; i > 0; --i) history[i] = history[i - 1];
    history[0] = {day_key, 0, 0};
    for (size_t i = 1; i < kFocusHistoryDays; ++i) {
        const time_t age = current - focus_day_epoch(history[i].day_key);
        if (history[i].day_key <= 0 || age < 0 || age >= 7 * kDaySeconds) history[i] = {};
    }
}

FocusDay& subject_focus_day(PersistentState& state, int32_t day_key) {
    const char* subject = state.focus.subject[0] ? state.focus.subject : "自主学习";
    uint8_t index = 0;
    for (; index < state.subject_focus_count; ++index)
        if (std::strcmp(state.subject_focus[index].subject, subject) == 0) break;
    if (index == state.subject_focus_count) {
        if (index >= kMaxFocusSubjects - 1) {
            index = kMaxFocusSubjects - 1;
            subject = "其他";
            for (uint8_t i = 0; i < state.subject_focus_count; ++i)
                if (std::strcmp(state.subject_focus[i].subject, subject) == 0) { index = i; break; }
        }
        if (index >= state.subject_focus_count) {
            ++state.subject_focus_count;
            state.subject_focus[index] = {};
            copy_text(state.subject_focus[index].subject, sizeof(FocusSubjectStats::subject), subject);
        }
    }
    roll_history(state.subject_focus[index].history, day_key);
    return state.subject_focus[index].history[0];
}
}  // namespace

void Model::roll_focus_day(int32_t day_key) {
    if (day_key < 0 || state_.focus.history[0].day_key == day_key) return;
    roll_history(state_.focus.history, day_key);
    state_.focus.today_focus_seconds = 0;
    state_.focus.completed_cycles = 0;
    for (uint8_t i = 0; i < state_.subject_focus_count; ++i)
        roll_history(state_.subject_focus[i].history, day_key);
}

bool Model::tick_focus(uint32_t elapsed_seconds, int32_t day_key) {
    ModelGuard guard(*this);
    if (!guard.locked()) return false;
    roll_focus_day(day_key);
    FocusState& focus = state_.focus;
    if (focus.status != FocusStatus::kRunning && focus.status != FocusStatus::kBreak) return false;
    bool phase_changed = false;
    const uint32_t previous_minutes = focus.today_focus_seconds / 60;
    while (elapsed_seconds > 0) {
        const uint32_t consumed = std::min(elapsed_seconds, focus.remaining_seconds);
        if (focus.status == FocusStatus::kRunning) {
            focus.today_focus_seconds += consumed;
            focus.history[0].focus_seconds += consumed;
            subject_focus_day(state_, focus.history[0].day_key).focus_seconds += consumed;
        }
        focus.remaining_seconds -= consumed;
        elapsed_seconds -= consumed;
        if (focus.remaining_seconds > 0) break;
        phase_changed = true;
        if (focus.status == FocusStatus::kRunning) {
            ++focus.completed_cycles;
            ++focus.history[0].completed_cycles;
            ++subject_focus_day(state_, focus.history[0].day_key).completed_cycles;
            focus.status = FocusStatus::kBreak;
            focus.paused_phase = FocusStatus::kBreak;
            focus.remaining_seconds = static_cast<uint32_t>(focus.break_minutes) * 60U;
            if (focus.task_id != 0) {
                focus.pending_task_id = focus.task_id;
                focus.pending_task_due_epoch = focus.task_due_epoch;
                focus.status = FocusStatus::kPaused;
                break;
            }
        } else {
            focus.status = FocusStatus::kRunning;
            focus.paused_phase = FocusStatus::kRunning;
            focus.remaining_seconds = static_cast<uint32_t>(focus.work_minutes) * 60U;
        }
    }
    // Checkpoint at minute boundaries; pauses/abandon/phase changes also save.
    if ((phase_changed || focus.today_focus_seconds / 60 != previous_minutes) && save() != ESP_OK) return false;
    return phase_changed;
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
    const size_t password_length = strnlen(settings.web_password,
                                           sizeof(settings.web_password));
    if (settings.volume_percent > 100 || settings.quiet_start_minute >= 1440 ||
        settings.quiet_end_minute >= 1440 ||
        password_length == sizeof(settings.web_password) ||
        (password_length < 12 &&
         (password_length != 9 ||
          std::memcmp(settings.web_password, "dormhub42", 10) != 0))) {
        return ESP_ERR_INVALID_ARG;
    }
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
