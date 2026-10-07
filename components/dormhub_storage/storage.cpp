#include "dormhub/storage.hpp"

#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <strings.h>
#include <initializer_list>

#include "cJSON.h"
#include "dormhub/board.hpp"
#include "dormhub/model.hpp"
#include "dormhub/focus_recovery.hpp"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "wear_levelling.h"

namespace dormhub::storage {
namespace {

constexpr char kTag[] = "storage";
constexpr char kFlashRoot[] = "/flash";
constexpr char kSdRoot[] = "/sdcard";
constexpr size_t kMaxJsonBytes = 64 * 1024;
wl_handle_t s_wl_handle = WL_INVALID_HANDLE;
bool s_flash_ready;

class SdGuard final {
public:
    explicit SdGuard(uint32_t timeout_ms = 2000) : locked_(board::sd_lock(timeout_ms) == ESP_OK) {}
    ~SdGuard() { if (locked_) board::sd_unlock(); }
    bool locked() const { return locked_; }
private:
    bool locked_;
};

bool ensure_directory(const char* path) {
    return mkdir(path, 0775) == 0 || errno == EEXIST;
}

void recover_atomic_file(const char* path) {
    char temporary[192]{};
    if (std::snprintf(temporary, sizeof(temporary), "%s.tmp", path) <= 0) return;
    struct stat target{};
    struct stat pending{};
    if (stat(temporary, &pending) != 0) return;
    if (pending.st_size <= 0) {
        (void)unlink(temporary);
        return;
    }
    if (stat(path, &target) != 0) {
        (void)rename(temporary, path);
    } else {
        (void)unlink(temporary);
    }
}

esp_err_t write_atomic_unlocked(const char* path, const char* data, size_t length) {
    if (path == nullptr || data == nullptr) return ESP_ERR_INVALID_ARG;
    char temporary[192]{};
    char backup[192]{};
    const int written = std::snprintf(temporary, sizeof(temporary), "%s.tmp", path);
    const int backup_written = std::snprintf(backup, sizeof(backup), "%s.bak", path);
    if (written <= 0 || static_cast<size_t>(written) >= sizeof(temporary) ||
        backup_written <= 0 || static_cast<size_t>(backup_written) >= sizeof(backup)) {
        return ESP_ERR_INVALID_SIZE;
    }
    FILE* file = std::fopen(temporary, "wb");
    if (file == nullptr) {
        ESP_LOGW(kTag, "open failed path=%s errno=%d", temporary, errno);
        return ESP_FAIL;
    }
    bool ok = std::fwrite(data, 1, length, file) == length;
    if (!ok) ESP_LOGW(kTag, "write failed path=%s errno=%d", temporary, errno);
    if (ok) ok = std::fflush(file) == 0;
    if (!ok) ESP_LOGW(kTag, "flush failed path=%s errno=%d", temporary, errno);
    // ESP-IDF's FatFS VFS may report fsync as unsupported even after fflush
    // has committed the data. Treat it as a best-effort durability hint.
    if (ok) (void)fsync(fileno(file));
    if (std::fclose(file) != 0) {
        ESP_LOGW(kTag, "close failed path=%s errno=%d", temporary, errno);
        ok = false;
    }
    if (!ok) {
        (void)unlink(temporary);
        return ESP_FAIL;
    }
    // FatFS does not replace an existing destination with rename(). Preserve
    // the old file until the new one is in place, then remove the backup.
    (void)unlink(backup);
    const bool had_target = rename(path, backup) == 0;
    if (!had_target && errno != ENOENT) {
        ESP_LOGW(kTag, "backup rename failed path=%s errno=%d", path, errno);
        (void)unlink(temporary);
        return ESP_FAIL;
    }
    if (rename(temporary, path) != 0) {
        ESP_LOGW(kTag, "install rename failed path=%s errno=%d", path, errno);
        if (had_target) (void)rename(backup, path);
        (void)unlink(temporary);
        return ESP_FAIL;
    }
    if (had_target) (void)unlink(backup);
    return ESP_OK;
}

void add_string(cJSON* object, const char* name, const char* value) {
    cJSON_AddStringToObject(object, name, value == nullptr ? "" : value);
}

void add_number(cJSON* object, const char* name, double value) {
    cJSON_AddNumberToObject(object, name, value);
}

cJSON* state_to_json(const PersistentState& state) {
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) return nullptr;
    cJSON_AddNumberToObject(root, "schema", 3);
    cJSON* semester = cJSON_AddObjectToObject(root, "semester");
    add_number(semester, "start", state.semester.start_epoch);
    add_number(semester, "end", state.semester.end_epoch);
    add_number(semester, "weeks", state.semester.total_weeks);

    cJSON* courses = cJSON_AddArrayToObject(root, "courses");
    for (uint8_t i = 0; i < state.course_count; ++i) {
        const Course& course = state.courses[i];
        cJSON* item = cJSON_CreateObject();
        add_string(item, "name", course.name);
        add_string(item, "room", course.room);
        add_string(item, "teacher", course.teacher);
        add_number(item, "id", course.id);
        add_number(item, "weekday", course.weekday);
        add_number(item, "start_minute", course.start_minute);
        add_number(item, "end_minute", course.end_minute);
        add_number(item, "week_mask", course.week_mask);
        add_number(item, "parity", static_cast<uint8_t>(course.parity));
        add_number(item, "remind_minutes", course.remind_minutes);
        cJSON_AddBoolToObject(item, "enabled", course.enabled != 0);
        cJSON_AddItemToArray(courses, item);
    }

    cJSON* exceptions = cJSON_AddArrayToObject(root, "course_exceptions");
    for (uint8_t i = 0; i < state.course_exception_count; ++i) {
        const CourseException& exception = state.course_exceptions[i];
        cJSON* item = cJSON_CreateObject();
        add_number(item, "date", exception.date_epoch);
        add_number(item, "course_id", exception.course_id);
        add_string(item, "course", exception.course_name);
        add_string(item, "room", exception.room);
        add_number(item, "weekday", exception.weekday);
        add_number(item, "start_minute", exception.start_minute);
        add_number(item, "end_minute", exception.end_minute);
        add_number(item, "type", static_cast<uint8_t>(exception.type));
        cJSON_AddBoolToObject(item, "enabled", exception.enabled != 0);
        cJSON_AddItemToArray(exceptions, item);
    }

    cJSON* tasks = cJSON_AddArrayToObject(root, "tasks");
    for (uint8_t i = 0; i < state.task_count; ++i) {
        const TaskItem& task = state.tasks[i];
        cJSON* item = cJSON_CreateObject();
        add_number(item, "id", task.id);
        add_string(item, "title", task.title);
        add_string(item, "description", task.description);
        add_string(item, "course", task.course);
        add_number(item, "due", task.due_epoch);
        add_number(item, "reminder", task.reminder_epoch);
        add_number(item, "type", static_cast<uint8_t>(task.type));
        add_number(item, "status", static_cast<uint8_t>(task.status));
        add_number(item, "priority", task.priority);
        add_number(item, "repeat", static_cast<uint8_t>(task.repeat));
        cJSON_AddBoolToObject(item, "reminder_fired", task.reminder_fired != 0);
        cJSON_AddBoolToObject(item, "can_undo_repeat", task.repeat != RepeatRule::kNone && state.task_completions[i].valid != 0);
        const TaskCompletion& previous = state.task_completions[i];
        if (previous.valid) {
            cJSON* undo = cJSON_AddObjectToObject(item, "completion");
            add_number(undo, "due", previous.due_epoch);
            add_number(undo, "reminder", previous.reminder_epoch);
            add_number(undo, "status", static_cast<uint8_t>(previous.status));
            cJSON_AddBoolToObject(undo, "completed", previous.completed != 0);
            cJSON_AddBoolToObject(undo, "reminder_fired", previous.reminder_fired != 0);
        }
        cJSON_AddItemToArray(tasks, item);
    }

    cJSON* alarms = cJSON_AddArrayToObject(root, "alarms");
    for (uint8_t i = 0; i < state.alarm_count; ++i) {
        const AlarmItem& alarm = state.alarms[i];
        cJSON* item = cJSON_CreateObject();
        add_number(item, "id", alarm.id);
        add_string(item, "title", alarm.title);
        add_number(item, "one_shot", alarm.one_shot_epoch);
        add_number(item, "minute", alarm.minute_of_day);
        add_number(item, "weekdays", alarm.weekday_mask);
        add_number(item, "snooze", alarm.snooze_minutes);
        add_number(item, "type", static_cast<uint8_t>(alarm.type));
        cJSON_AddBoolToObject(item, "enabled", alarm.enabled != 0);
        cJSON_AddBoolToObject(item, "gradual", alarm.gradual_volume != 0);
        cJSON_AddBoolToObject(item, "fired_latch", alarm.fired_latch != 0);
        cJSON_AddItemToArray(alarms, item);
    }

    cJSON* focus = cJSON_AddObjectToObject(root, "focus");
    add_string(focus, "subject", state.focus.subject);
    add_number(focus, "work_minutes", state.focus.work_minutes);
    add_number(focus, "break_minutes", state.focus.break_minutes);
    add_number(focus, "today_seconds", state.focus.today_focus_seconds);
    add_number(focus, "cycles", state.focus.completed_cycles);
    add_number(focus, "remaining_seconds", state.focus.remaining_seconds);
    add_number(focus, "status", static_cast<uint8_t>(state.focus.status));
    add_number(focus, "paused_phase", static_cast<uint8_t>(state.focus.paused_phase));
    add_number(focus, "task_id", state.focus.task_id);
    add_number(focus, "task_due", state.focus.task_due_epoch);
    add_number(focus, "pending_task_id", state.focus.pending_task_id);
    add_number(focus, "pending_task_due", state.focus.pending_task_due_epoch);
    cJSON_AddBoolToObject(focus, "awaiting_completion", state.focus.pending_task_id != 0);
    cJSON* history = cJSON_AddArrayToObject(focus, "history");
    for (const FocusDay& day : state.focus.history) {
        cJSON* item = cJSON_CreateObject();
        add_number(item, "day", day.day_key);
        add_number(item, "seconds", day.focus_seconds);
        add_number(item, "cycles", day.completed_cycles);
        cJSON_AddItemToArray(history, item);
    }

    cJSON* subjects = cJSON_AddArrayToObject(focus, "subject_history");
    for (uint8_t i = 0; i < state.subject_focus_count; ++i) {
        const FocusSubjectStats& stats = state.subject_focus[i];
        cJSON* item = cJSON_CreateObject();
        add_string(item, "subject", stats.subject);
        uint32_t seconds = 0;
        cJSON* days = cJSON_AddArrayToObject(item, "days");
        for (const FocusDay& day : stats.history) {
            cJSON* entry = cJSON_CreateObject();
            add_number(entry, "day", day.day_key);
            add_number(entry, "seconds", day.focus_seconds);
            add_number(entry, "cycles", day.completed_cycles);
            seconds += day.focus_seconds;
            cJSON_AddItemToArray(days, entry);
        }
        add_number(item, "seconds", seconds);
        cJSON_AddItemToArray(subjects, item);
    }
    cJSON* rules = cJSON_AddArrayToObject(root, "calendar_rules");
    for (uint8_t i = 0; i < state.calendar_rule_count; ++i) {
        const CalendarRule& rule = state.calendar_rules[i];
        cJSON* item = cJSON_CreateObject();
        add_number(item, "id", rule.id);
        add_number(item, "type", static_cast<uint8_t>(rule.type));
        add_number(item, "start_date", rule.start_date);
        add_number(item, "end_date", rule.end_date);
        add_number(item, "source_date", rule.source_date);
        cJSON_AddItemToArray(rules, item);
    }

    cJSON* tools = cJSON_AddArrayToObject(root, "dorm_tools");
    for (uint8_t i = 0; i < state.dorm_item_count; ++i) {
        const DormItem& tool = state.dorm_items[i];
        cJSON* item = cJSON_CreateObject();
        add_string(item, "title", tool.title);
        add_number(item, "due", tool.due_epoch);
        add_number(item, "type", static_cast<uint8_t>(tool.type));
        add_number(item, "repeat", static_cast<uint8_t>(tool.repeat));
        cJSON_AddBoolToObject(item, "completed", tool.completed != 0);
        cJSON_AddItemToArray(tools, item);
    }

    cJSON* settings = cJSON_AddObjectToObject(root, "settings");
    add_string(settings, "device_name", state.settings.device_name);
    add_string(settings, "wifi_ssid", state.settings.wifi_ssid);
    add_string(settings, "wifi_password", state.settings.wifi_password);
    add_string(settings, "web_password", state.settings.web_password);
    add_number(settings, "quiet_start", state.settings.quiet_start_minute);
    add_number(settings, "quiet_end", state.settings.quiet_end_minute);
    add_number(settings, "idle_timeout", state.settings.idle_timeout_seconds);
    add_number(settings, "sleep_timeout", state.settings.sleep_timeout_seconds);
    add_number(settings, "volume", state.settings.volume_percent);
    cJSON_AddBoolToObject(settings, "muted", state.settings.muted != 0);
    cJSON_AddBoolToObject(settings, "do_not_disturb", state.settings.do_not_disturb != 0);
    cJSON_AddBoolToObject(settings, "softap", state.settings.softap_enabled != 0);
    cJSON* reader = cJSON_AddObjectToObject(root, "reader");
    add_string(reader, "recent", state.reader.recent_path);
    add_number(reader, "offset", state.reader.byte_offset);
    return root;
}

const cJSON* member(const cJSON* object, const char* name) {
    return cJSON_GetObjectItemCaseSensitive(object, name);
}

void read_text(const cJSON* object, const char* name, char* output, size_t capacity) {
    const cJSON* value = member(object, name);
    if (cJSON_IsString(value) && value->valuestring != nullptr) {
        std::snprintf(output, capacity, "%s", value->valuestring);
    }
}

int64_t read_integer(const cJSON* object, const char* name, int64_t fallback) {
    const cJSON* value = member(object, name);
    return cJSON_IsNumber(value) ? static_cast<int64_t>(value->valuedouble) : fallback;
}

uint8_t read_bool(const cJSON* object, const char* name, uint8_t fallback) {
    const cJSON* value = member(object, name);
    return cJSON_IsBool(value) ? static_cast<uint8_t>(cJSON_IsTrue(value)) : fallback;
}

struct NumberBound { const char* key; int64_t low; int64_t high; };
struct TextBound { const char* key; size_t capacity; };
bool valid_fields(const cJSON* object, std::initializer_list<NumberBound> numbers = {},
                  std::initializer_list<TextBound> strings = {},
                  std::initializer_list<const char*> flags = {}) {
    if (!cJSON_IsObject(object)) return false;
    for (const auto& bound : numbers) {
        const auto* value = member(object, bound.key);
        if (value && (!cJSON_IsNumber(value) || !std::isfinite(value->valuedouble) ||
            std::floor(value->valuedouble) != value->valuedouble ||
            value->valuedouble < static_cast<double>(bound.low) ||
            value->valuedouble > static_cast<double>(bound.high))) return false;
    }
    for (const auto& bound : strings) {
        const auto* value = member(object, bound.key);
        if (value && (!cJSON_IsString(value) || !value->valuestring ||
                      std::strlen(value->valuestring) >= bound.capacity)) return false;
    }
    for (const auto* key : flags) {
        const auto* value = member(object, key);
        if (value && !cJSON_IsBool(value)) return false;
    }
    return true;
}
template<class Check> bool valid_array(const cJSON* root, const char* key, size_t capacity, Check check) {
    const auto* array = member(root, key);
    if (!array) return true;
    if (!cJSON_IsArray(array) || cJSON_GetArraySize(array) > static_cast<int>(capacity)) return false;
    const cJSON* item;
    cJSON_ArrayForEach(item, array) if (!check(item)) return false;
    return true;
}
bool valid_day(const cJSON* item) {
    return valid_fields(item, {{"day", 0, 2100366}, {"seconds", 0, 0xffffffffLL}, {"cycles", 0, 65535}});
}
bool unique_ids(const cJSON* root, const char* key) {
    bool used[256]{};
    const cJSON* item;
    cJSON_ArrayForEach(item, member(root, key)) {
        const int64_t id = read_integer(item, "id", 0);
        if (id == 0) continue;
        if (id < 0 || id > 255 || used[id]) return false;
        used[id] = true;
    }
    return true;
}
bool valid_import(const cJSON* root) {
    constexpr int64_t last = 4102444800LL;
    if (!valid_fields(root, {{"schema", 2, 3}})) return false;
    const auto* semester = member(root, "semester");
    if (semester && !valid_fields(semester, {{"start", 0, last}, {"end", 0, last}, {"weeks", 1, 32}})) return false;
    const bool records =
        valid_array(root, "courses", kMaxCourses, [](const cJSON* item) {
            return valid_fields(item, {{"id", 0, 255}, {"weekday", 0, 6}, {"start_minute", 0, 1439},
                {"end_minute", 1, 1440}, {"week_mask", 0, 0xffffffffLL}, {"parity", 0, 2}, {"remind_minutes", 0, 180}},
                {{"name", 48}, {"room", 24}, {"teacher", 32}}, {"enabled"});
        }) && valid_array(root, "tasks", kMaxTasks, [last](const cJSON* item) {
            const auto* undo = member(item, "completion");
            return valid_fields(item, {{"id", 0, 255}, {"due", 0, last}, {"reminder", 0, last},
                {"type", 0, 3}, {"status", 0, 2}, {"priority", 0, 3}, {"repeat", 0, 4}},
                {{"title", 64}, {"description", 128}, {"course", 48}}, {"reminder_fired"}) &&
                (!undo || valid_fields(undo, {{"due", 0, last}, {"reminder", 0, last}, {"status", 0, 2}}, {},
                    {"completed", "reminder_fired"}));
        }) && valid_array(root, "alarms", kMaxAlarms, [last](const cJSON* item) {
            return valid_fields(item, {{"id", 0, 255}, {"one_shot", 0, last}, {"minute", 0, 1439},
                {"weekdays", 0, 127}, {"snooze", 0, 60}, {"type", 0, 2}}, {{"title", 48}},
                {"enabled", "gradual", "fired_latch"});
        }) && valid_array(root, "course_exceptions", kMaxCourseExceptions, [last](const cJSON* item) {
            return valid_fields(item, {{"date", 0, last}, {"course_id", 0, 255}, {"weekday", 0, 6},
                {"start_minute", 0, 1439}, {"end_minute", 0, 1440}, {"type", 0, 2}},
                {{"course", 48}, {"room", 24}}, {"enabled"});
        }) && valid_array(root, "calendar_rules", kMaxCalendarRules, [last](const cJSON* item) {
            return valid_fields(item, {{"id", 0, 255}, {"type", 0, 1}, {"start_date", 1, last},
                {"end_date", 1, last}, {"source_date", 0, last}});
        }) && valid_array(root, "dorm_tools", kMaxDormItems, [last](const cJSON* item) {
            return valid_fields(item, {{"due", 0, last}, {"type", 0, 6}, {"repeat", 0, 4}},
                {{"title", 64}}, {"completed"});
        });
    if (!records || !unique_ids(root, "courses") || !unique_ids(root, "tasks") ||
        !unique_ids(root, "alarms") || !unique_ids(root, "calendar_rules")) return false;
    const auto* focus = member(root, "focus");
    if (focus && (!valid_fields(focus, {{"work_minutes", 1, kMaxFocusWorkMinutes},
        {"break_minutes", 1, kMaxFocusBreakMinutes}, {"today_seconds", 0, 0xffffffffLL}, {"cycles", 0, 65535},
        {"remaining_seconds", 0, kMaxFocusWorkMinutes * 60}, {"status", 0, 3}, {"paused_phase", 0, 3},
        {"task_id", 0, 255}, {"pending_task_id", 0, 255}, {"task_due", 0, last}, {"pending_task_due", 0, last}},
        {{"subject", 48}}, {"awaiting_completion"}) ||
        !valid_array(focus, "history", kFocusHistoryDays, valid_day) ||
        !valid_array(focus, "subject_history", kMaxFocusSubjects, [](const cJSON* item) {
            return valid_fields(item, {}, {{"subject", 48}}) &&
                valid_array(item, "days", kFocusHistoryDays, valid_day);
        }))) return false;
    const auto* settings = member(root, "settings");
    if (settings && !valid_fields(settings, {{"quiet_start", 0, 1439}, {"quiet_end", 0, 1439},
        {"idle_timeout", 0, 65535}, {"sleep_timeout", 0, 65535}, {"volume", 0, 100}},
        {{"device_name", 32}, {"wifi_ssid", 33}, {"wifi_password", 65}, {"web_password", 33}},
        {"muted", "do_not_disturb", "softap"})) return false;
    const auto* reader = member(root, "reader");
    return !reader || valid_fields(reader, {{"offset", 0, 0xffffffffLL}}, {{"recent", 128}});
}

esp_err_t parse_state(const cJSON* root, PersistentState& state) {
    const auto* schema_value = member(root, "schema");
    if (!cJSON_IsObject(root) || !cJSON_IsNumber(schema_value) ||
        (schema_value->valuedouble != 2 && schema_value->valuedouble != 3)) return ESP_ERR_INVALID_VERSION;
    const int64_t schema = static_cast<int64_t>(schema_value->valuedouble);
    if (!valid_import(root)) return ESP_ERR_INVALID_ARG;
    const cJSON* semester = member(root, "semester");
    if (cJSON_IsObject(semester)) {
        state.semester.start_epoch = read_integer(semester, "start", state.semester.start_epoch);
        state.semester.end_epoch = read_integer(semester, "end", state.semester.end_epoch);
        state.semester.total_weeks = read_integer(semester, "weeks", state.semester.total_weeks);
    }

    const cJSON* courses = member(root, "courses");
    if (cJSON_IsArray(courses)) {
        if (cJSON_GetArraySize(courses) > static_cast<int>(kMaxCourses)) return ESP_ERR_INVALID_SIZE;
        state.course_count = 0;
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, courses) {
            if (state.course_count >= kMaxCourses || !cJSON_IsObject(item)) break;
            Course& course = state.courses[state.course_count++];
            course = {};
            read_text(item, "name", course.name, sizeof(course.name));
            read_text(item, "room", course.room, sizeof(course.room));
            read_text(item, "teacher", course.teacher, sizeof(course.teacher));
            course.id = read_integer(item, "id", 0);
            course.weekday = read_integer(item, "weekday", 0);
            course.start_minute = read_integer(item, "start_minute", 0);
            course.end_minute = read_integer(item, "end_minute", 0);
            course.week_mask = read_integer(item, "week_mask", 0);
            course.parity = static_cast<WeekParity>(read_integer(item, "parity", 0));
            course.remind_minutes = read_integer(item, "remind_minutes", 20);
            course.enabled = read_bool(item, "enabled", 1);
        }
    }

    const cJSON* exceptions = member(root, "course_exceptions");
    if (cJSON_IsArray(exceptions)) {
        if (cJSON_GetArraySize(exceptions) > static_cast<int>(kMaxCourseExceptions)) return ESP_ERR_INVALID_SIZE;
        state.course_exception_count = 0;
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, exceptions) {
            if (state.course_exception_count >= kMaxCourseExceptions || !cJSON_IsObject(item)) break;
            CourseException& exception = state.course_exceptions[state.course_exception_count++];
            exception = {};
            exception.date_epoch = read_integer(item, "date", 0);
            exception.course_id = read_integer(item, "course_id", 0);
            read_text(item, "course", exception.course_name, sizeof(exception.course_name));
            read_text(item, "room", exception.room, sizeof(exception.room));
            exception.weekday = read_integer(item, "weekday", 0);
            exception.start_minute = read_integer(item, "start_minute", 0);
            exception.end_minute = read_integer(item, "end_minute", 0);
            exception.type = static_cast<CourseExceptionType>(read_integer(item, "type", 0));
            exception.enabled = read_bool(item, "enabled", 1);
        }
    }

    const cJSON* tasks = member(root, "tasks");
    if (cJSON_IsArray(tasks)) {
        if (cJSON_GetArraySize(tasks) > static_cast<int>(kMaxTasks)) return ESP_ERR_INVALID_SIZE;
        state.task_count = 0;
        std::memset(state.task_completions, 0, sizeof(state.task_completions));
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, tasks) {
            if (state.task_count >= kMaxTasks || !cJSON_IsObject(item)) break;
            TaskItem& task = state.tasks[state.task_count++];
            task = {};
            task.id = read_integer(item, "id", 0);
            // JSON v3 carries the reminder latch explicitly; it is not a
            // legacy record requiring the model's metadata migration reset.
            task.metadata_version = schema == 3 ? 1 : 0;
            read_text(item, "title", task.title, sizeof(task.title));
            read_text(item, "description", task.description, sizeof(task.description));
            read_text(item, "course", task.course, sizeof(task.course));
            task.due_epoch = read_integer(item, "due", 0);
            task.reminder_epoch = read_integer(item, "reminder", 0);
            task.type = static_cast<TaskType>(read_integer(item, "type", 0));
            task.status = static_cast<TaskStatus>(read_integer(item, "status", 0));
            task.priority = read_integer(item, "priority", 0);
            task.repeat = static_cast<RepeatRule>(read_integer(item, "repeat", 0));
            task.completed = task.status == TaskStatus::kCompleted;
            task.reminder_fired = read_bool(item, "reminder_fired", 0);
            const cJSON* undo = member(item, "completion");
            if (cJSON_IsObject(undo) && task.id != 0) {
                TaskCompletion& previous = state.task_completions[state.task_count - 1];
                previous.task_id = task.id;
                previous.valid = 1;
                previous.due_epoch = read_integer(undo, "due", 0);
                previous.reminder_epoch = read_integer(undo, "reminder", 0);
                previous.status = static_cast<TaskStatus>(read_integer(undo, "status", 0));
                previous.completed = read_bool(undo, "completed", 0);
                previous.reminder_fired = read_bool(undo, "reminder_fired", 0);
            }
        }
    }

    const cJSON* alarms = member(root, "alarms");
    if (cJSON_IsArray(alarms)) {
        if (cJSON_GetArraySize(alarms) > static_cast<int>(kMaxAlarms)) return ESP_ERR_INVALID_SIZE;
        state.alarm_count = 0;
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, alarms) {
            if (state.alarm_count >= kMaxAlarms || !cJSON_IsObject(item)) break;
            AlarmItem& alarm = state.alarms[state.alarm_count++];
            alarm = {};
            alarm.id = read_integer(item, "id", 0);
            read_text(item, "title", alarm.title, sizeof(alarm.title));
            alarm.one_shot_epoch = read_integer(item, "one_shot", 0);
            alarm.minute_of_day = read_integer(item, "minute", 0);
            alarm.weekday_mask = read_integer(item, "weekdays", 0);
            alarm.snooze_minutes = read_integer(item, "snooze", 5);
            alarm.type = static_cast<AlarmType>(read_integer(item, "type", 0));
            alarm.enabled = read_bool(item, "enabled", 1);
            alarm.gradual_volume = read_bool(item, "gradual", 1);
            alarm.fired_latch = read_bool(item, "fired_latch", 0);
            // Reject out-of-range records here rather than letting them reach
            // the model's validate(): the import body is caller-supplied, and
            // Model::replace would only report a generic invalid-argument.
            // Bounds live in model.hpp so they cannot drift from the other
            // two enforcement points.
            if (!alarm_in_range(alarm)) return ESP_ERR_INVALID_ARG;
        }
    }

    const cJSON* focus = member(root, "focus");
    if (cJSON_IsObject(focus)) {
        read_text(focus, "subject", state.focus.subject, sizeof(state.focus.subject));
        state.focus.work_minutes = read_integer(focus, "work_minutes", state.focus.work_minutes);
        state.focus.break_minutes = read_integer(focus, "break_minutes", state.focus.break_minutes);
        state.focus.today_focus_seconds = read_integer(focus, "today_seconds", 0);
        state.focus.completed_cycles = read_integer(focus, "cycles", 0);
        state.focus.status = static_cast<FocusStatus>(schema == 3 ? read_integer(focus, "status", 0) : 0);
        state.focus.paused_phase = static_cast<FocusStatus>(read_integer(focus, "paused_phase", 1));
        state.focus.remaining_seconds = schema == 3 ? read_integer(focus, "remaining_seconds", state.focus.work_minutes * 60U)
                                                    : state.focus.work_minutes * 60U;
        state.focus.task_id = read_integer(focus, "task_id", 0);
        state.focus.task_due_epoch = read_integer(focus, "task_due", 0);
        state.focus.pending_task_id = read_integer(focus, "pending_task_id", 0);
        state.focus.pending_task_due_epoch = read_integer(focus, "pending_task_due", 0);
        (void)pause_restored_focus(state.focus);
        const cJSON* history = member(focus, "history");
        if (cJSON_IsArray(history)) {
            size_t index = 0;
            const cJSON* item = nullptr;
            cJSON_ArrayForEach(item, history) {
                if (index >= kFocusHistoryDays || !cJSON_IsObject(item)) break;
                state.focus.history[index].day_key = read_integer(item, "day", 0);
                state.focus.history[index].focus_seconds = read_integer(item, "seconds", 0);
                state.focus.history[index].completed_cycles = read_integer(item, "cycles", 0);
                ++index;
            }
            while (index < kFocusHistoryDays) state.focus.history[index++] = {};
        }
        const cJSON* subjects = member(focus, "subject_history");
        if (cJSON_IsArray(subjects)) {
            if (cJSON_GetArraySize(subjects) > static_cast<int>(kMaxFocusSubjects)) return ESP_ERR_INVALID_SIZE;
            state.subject_focus_count = 0;
            std::memset(state.subject_focus, 0, sizeof(state.subject_focus));
            const cJSON* item;
            cJSON_ArrayForEach(item, subjects) {
                if (!cJSON_IsObject(item)) return ESP_ERR_INVALID_ARG;
                FocusSubjectStats& stats = state.subject_focus[state.subject_focus_count++];
                read_text(item, "subject", stats.subject, sizeof(stats.subject));
                const cJSON* days = member(item, "days");
                if (!cJSON_IsArray(days) || cJSON_GetArraySize(days) > static_cast<int>(kFocusHistoryDays)) return ESP_ERR_INVALID_ARG;
                size_t index = 0;
                const cJSON* day;
                cJSON_ArrayForEach(day, days) {
                    stats.history[index].day_key = read_integer(day, "day", 0);
                    stats.history[index].focus_seconds = read_integer(day, "seconds", 0);
                    stats.history[index].completed_cycles = read_integer(day, "cycles", 0);
                    ++index;
                }
            }
        } else if (schema == 2) {
            state.subject_focus_count = 0;
            std::memset(state.subject_focus, 0, sizeof(state.subject_focus));
        }
    }

    const cJSON* rules = member(root, "calendar_rules");
    if (cJSON_IsArray(rules)) {
        if (cJSON_GetArraySize(rules) > static_cast<int>(kMaxCalendarRules)) return ESP_ERR_INVALID_SIZE;
        state.calendar_rule_count = 0;
        const cJSON* item;
        cJSON_ArrayForEach(item, rules) {
            if (!cJSON_IsObject(item)) return ESP_ERR_INVALID_ARG;
            CalendarRule& rule = state.calendar_rules[state.calendar_rule_count++];
            rule = {};
            rule.id = read_integer(item, "id", 0);
            rule.type = static_cast<CalendarRuleType>(read_integer(item, "type", 0));
            rule.start_date = read_integer(item, "start_date", 0);
            rule.end_date = read_integer(item, "end_date", 0);
            rule.source_date = read_integer(item, "source_date", 0);
        }
    }

    const cJSON* tools = member(root, "dorm_tools");
    if (cJSON_IsArray(tools)) {
        if (cJSON_GetArraySize(tools) > static_cast<int>(kMaxDormItems)) return ESP_ERR_INVALID_SIZE;
        state.dorm_item_count = 0;
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, tools) {
            if (state.dorm_item_count >= kMaxDormItems || !cJSON_IsObject(item)) break;
            DormItem& tool = state.dorm_items[state.dorm_item_count++];
            tool = {};
            read_text(item, "title", tool.title, sizeof(tool.title));
            tool.due_epoch = read_integer(item, "due", 0);
            tool.type = static_cast<DormItemType>(read_integer(item, "type", 0));
            tool.repeat = static_cast<RepeatRule>(read_integer(item, "repeat", 0));
            tool.completed = read_bool(item, "completed", 0);
        }
    }

    const cJSON* settings = member(root, "settings");
    if (cJSON_IsObject(settings)) {
        read_text(settings, "device_name", state.settings.device_name, sizeof(state.settings.device_name));
        read_text(settings, "wifi_ssid", state.settings.wifi_ssid, sizeof(state.settings.wifi_ssid));
        read_text(settings, "wifi_password", state.settings.wifi_password, sizeof(state.settings.wifi_password));
        read_text(settings, "web_password", state.settings.web_password, sizeof(state.settings.web_password));
        state.settings.quiet_start_minute = read_integer(settings, "quiet_start", state.settings.quiet_start_minute);
        state.settings.quiet_end_minute = read_integer(settings, "quiet_end", state.settings.quiet_end_minute);
        state.settings.idle_timeout_seconds = read_integer(settings, "idle_timeout", state.settings.idle_timeout_seconds);
        state.settings.sleep_timeout_seconds = read_integer(settings, "sleep_timeout", state.settings.sleep_timeout_seconds);
        state.settings.volume_percent = read_integer(settings, "volume", state.settings.volume_percent);
        state.settings.muted = read_bool(settings, "muted", state.settings.muted);
        state.settings.do_not_disturb = read_bool(settings, "do_not_disturb", state.settings.do_not_disturb);
        state.settings.softap_enabled = read_bool(settings, "softap", state.settings.softap_enabled);
    }
    const cJSON* reader = member(root, "reader");
    if (cJSON_IsObject(reader)) {
        read_text(reader, "recent", state.reader.recent_path, sizeof(state.reader.recent_path));
        state.reader.byte_offset = read_integer(reader, "offset", 0);
    }
    return ESP_OK;
}

// Callers must already hold whatever lock the destination needs: the SD paths
// are reached under an SdGuard, and the /flash paths need none. The function
// therefore takes no lock itself.
esp_err_t write_json_file(const char* path, const cJSON* value) {
    char* text = cJSON_PrintUnformatted(value);
    if (text == nullptr) return ESP_ERR_NO_MEM;
    const esp_err_t result = std::strlen(text) > kMaxJsonBytes
                                 ? ESP_ERR_INVALID_SIZE
                                 : write_atomic_unlocked(path, text, std::strlen(text));
    cJSON_free(text);
    return result;
}

bool supported_reader_file(const char* name, bool* markdown) {
    const char* extension = std::strrchr(name, '.');
    if (extension == nullptr) return false;
    if (strcasecmp(extension, ".txt") == 0) {
        if (markdown != nullptr) *markdown = false;
        return true;
    }
    if (strcasecmp(extension, ".md") == 0 || strcasecmp(extension, ".markdown") == 0) {
        if (markdown != nullptr) *markdown = true;
        return true;
    }
    return false;
}

}  // namespace

esp_err_t initialize() {
    const esp_vfs_fat_mount_config_t mount_config{
        .format_if_mount_failed = true,
        .max_files = 8,
        .allocation_unit_size = 4096,
        .disk_status_check_enable = false,
        .use_one_fat = false,
    };
    const esp_err_t flash_result = esp_vfs_fat_spiflash_mount_rw_wl(
        kFlashRoot, "storage", &mount_config, &s_wl_handle);
    s_flash_ready = flash_result == ESP_OK;
    if (!s_flash_ready) ESP_LOGW(kTag, "Flash storage unavailable: %s", esp_err_to_name(flash_result));
    else {
        (void)ensure_directory("/flash/config");
        (void)ensure_directory("/flash/backup");
        recover_atomic_file("/flash/config/device.json");
    }

    if (board::sd_mounted()) {
        SdGuard guard;
        if (!guard.locked()) return ESP_ERR_TIMEOUT;
        const char* directories[]{"/sdcard/config", "/sdcard/data", "/sdcard/assets",
                                  "/sdcard/assets/audio", "/sdcard/assets/books",
                                  "/sdcard/logs", "/sdcard/backup"};
        for (const char* directory : directories) {
            if (!ensure_directory(directory)) {
                ESP_LOGW(kTag, "Cannot create %s", directory);
            }
        }
        const char* files[]{"/sdcard/data/timetable.json", "/sdcard/data/tasks.json",
                            "/sdcard/data/alarms.json", "/sdcard/data/focus.json",
                            "/sdcard/data/dorm_tools.json", "/sdcard/config/device.json"};
        for (const char* file : files) recover_atomic_file(file);
    }
    ESP_LOGI(kTag, "storage flash=%s sd=%s", s_flash_ready ? "ready" : "degraded",
             board::sd_mounted() ? "ready" : "absent");
    return s_flash_ready || board::sd_mounted() ? ESP_OK : ESP_ERR_NOT_FOUND;
}

bool flash_ready() { return s_flash_ready; }
bool sd_ready() { return board::sd_mounted(); }

esp_err_t export_json(char** output) {
    if (output == nullptr) return ESP_ERR_INVALID_ARG;
    Model& model = Model::instance();
    ESP_RETURN_ON_ERROR(model.lock(), kTag, "model lock failed");
    cJSON* root = state_to_json(model.state());
    model.unlock();
    if (root == nullptr) return ESP_ERR_NO_MEM;
    *output = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return *output == nullptr ? ESP_ERR_NO_MEM : ESP_OK;
}

void free_json(char* output) { cJSON_free(output); }

esp_err_t import_json(const char* json, size_t length) {
    if (json == nullptr || length == 0 || length > kMaxJsonBytes) return ESP_ERR_INVALID_ARG;
    cJSON* root = cJSON_ParseWithLength(json, length);
    if (root == nullptr) return ESP_ERR_INVALID_ARG;
    auto* candidate = static_cast<PersistentState*>(std::malloc(sizeof(PersistentState)));
    if (candidate == nullptr) { cJSON_Delete(root); return ESP_ERR_NO_MEM; }
    Model& model = Model::instance();
    const esp_err_t lock_result = model.lock();
    if (lock_result != ESP_OK) { std::free(candidate); cJSON_Delete(root); return lock_result; }
    *candidate = model.state();
    const esp_err_t parse_result = parse_state(root, *candidate);
    cJSON_Delete(root);
    if (parse_result != ESP_OK) { model.unlock(); std::free(candidate); return parse_result; }
    const esp_err_t result = model.replace(*candidate);
    model.unlock();
    std::free(candidate);
    return result;
}

esp_err_t sync_model_files() {
    Model& model = Model::instance();
    ESP_RETURN_ON_ERROR(model.lock(), kTag, "model lock failed");
    cJSON* root = state_to_json(model.state());
    model.unlock();
    if (root == nullptr) return ESP_ERR_NO_MEM;
    esp_err_t result = ESP_OK;
    if (s_flash_ready) result = write_json_file("/flash/config/device.json", root);
    if (board::sd_mounted()) {
        SdGuard guard;
        if (!guard.locked()) result = ESP_ERR_TIMEOUT;
        else {
            if (write_json_file("/sdcard/config/dormhub.json", root) != ESP_OK)
                result = ESP_FAIL;
            const struct { const char* key; const char* path; } files[]{
                {"courses", "/sdcard/data/timetable.json"},
                {"tasks", "/sdcard/data/tasks.json"},
                {"alarms", "/sdcard/data/alarms.json"},
                {"focus", "/sdcard/data/focus.json"},
                {"dorm_tools", "/sdcard/data/dorm_tools.json"},
                {"settings", "/sdcard/config/device.json"},
            };
            for (const auto& file : files) {
                const cJSON* source = member(root, file.key);
                if (source == nullptr) continue;
                cJSON* copy = cJSON_Duplicate(source, true);
                if (copy == nullptr || write_json_file(file.path, copy) != ESP_OK) result = ESP_FAIL;
                cJSON_Delete(copy);
            }
        }
    }
    cJSON_Delete(root);
    return result;
}

esp_err_t create_backup(const std::tm& local_time) {
    if (!board::sd_mounted()) return ESP_ERR_NOT_FOUND;
    char* json = nullptr;
    ESP_RETURN_ON_ERROR(export_json(&json), kTag, "backup export failed");
    char path[160]{};
    std::snprintf(path, sizeof(path), "/sdcard/backup/dormhub-%04d%02d%02d-%02d%02d%02d.json",
                  local_time.tm_year + 1900, local_time.tm_mon + 1, local_time.tm_mday,
                  local_time.tm_hour, local_time.tm_min, local_time.tm_sec);
    SdGuard guard;
    esp_err_t result = guard.locked() ? write_atomic_unlocked(path, json, std::strlen(json))
                                      : ESP_ERR_TIMEOUT;
    free_json(json);
    return result;
}

esp_err_t restore_latest_backup() {
    if (!board::sd_mounted()) return ESP_ERR_NOT_FOUND;
    char* buffer = static_cast<char*>(std::malloc(kMaxJsonBytes));
    if (buffer == nullptr) return ESP_ERR_NO_MEM;
    size_t length = 0;
    bool complete = false;
    esp_err_t read_result = ESP_OK;
    {
        SdGuard guard;
        if (!guard.locked()) { std::free(buffer); return ESP_ERR_TIMEOUT; }
        DIR* directory = opendir("/sdcard/backup");
        if (directory == nullptr) { std::free(buffer); return ESP_ERR_NOT_FOUND; }
        char latest[128]{};
        while (dirent* entry = readdir(directory)) {
            if (std::strlen(entry->d_name) >= sizeof(latest)) continue;
            if (std::strncmp(entry->d_name, "dormhub-", 8) == 0 &&
                std::strstr(entry->d_name, ".json") != nullptr &&
                std::strcmp(entry->d_name, latest) > 0) {
                std::memcpy(latest, entry->d_name, std::strlen(entry->d_name) + 1);
            }
        }
        closedir(directory);
        if (latest[0] == '\0') { std::free(buffer); return ESP_ERR_NOT_FOUND; }
        char path[192]{};
        std::snprintf(path, sizeof(path), "/sdcard/backup/%s", latest);
        FILE* file = std::fopen(path, "rb");
        if (file == nullptr) { std::free(buffer); return ESP_FAIL; }
        length = std::fread(buffer, 1, kMaxJsonBytes, file);
        complete = std::feof(file) != 0;
        if (std::fclose(file) != 0) read_result = ESP_FAIL;
    }
    const esp_err_t result = read_result != ESP_OK ? read_result :
                             (complete ? import_json(buffer, length) : ESP_ERR_INVALID_SIZE);
    std::free(buffer);
    return result;
}

esp_err_t append_environment(time_t timestamp, int32_t temperature_centi_c,
                             uint32_t humidity_centi_percent, int32_t dewpoint_centi_c,
                             const char* comfort) {
    if (!board::sd_mounted()) return ESP_ERR_NOT_FOUND;
    SdGuard guard;
    if (!guard.locked()) return ESP_ERR_TIMEOUT;
    const char* path = "/sdcard/data/environment.csv";
    struct stat status{};
    const bool fresh = stat(path, &status) != 0 || status.st_size == 0;
    FILE* file = std::fopen(path, "ab");
    if (file == nullptr) return ESP_FAIL;
    if (fresh) std::fprintf(file, "timestamp,temp_c,humidity_rh,dewpoint_c,comfort\n");
    std::fprintf(file, "%lld,%ld.%02ld,%lu.%02lu,%ld.%02ld,%s\n",
                 static_cast<long long>(timestamp),
                 static_cast<long>(temperature_centi_c / 100),
                 static_cast<long>(std::abs(temperature_centi_c % 100)),
                 static_cast<unsigned long>(humidity_centi_percent / 100),
                 static_cast<unsigned long>(humidity_centi_percent % 100),
                 static_cast<long>(dewpoint_centi_c / 100),
                 static_cast<long>(std::abs(dewpoint_centi_c % 100)), comfort);
    bool ok = std::fflush(file) == 0;
    if (!ok) ESP_LOGW(kTag, "environment flush failed errno=%d", errno);
    (void)fsync(fileno(file));
    if (std::fclose(file) != 0) {
        ESP_LOGW(kTag, "environment close failed errno=%d", errno);
        ok = false;
    }
    return ok ? ESP_OK : ESP_FAIL;
}

esp_err_t append_focus(time_t timestamp, uint32_t seconds, uint16_t cycles,
                       const char* subject) {
    if (!board::sd_mounted()) return ESP_ERR_NOT_FOUND;
    SdGuard guard;
    if (!guard.locked()) return ESP_ERR_TIMEOUT;
    const char* path = "/sdcard/data/focus.csv";
    struct stat status{};
    const bool fresh = stat(path, &status) != 0 || status.st_size == 0;
    FILE* file = std::fopen(path, "ab");
    if (file == nullptr) return ESP_FAIL;
    if (fresh) std::fprintf(file, "timestamp,focus_seconds,cycles,subject\n");
    std::fprintf(file, "%lld,%lu,%u,\"%s\"\n", static_cast<long long>(timestamp),
                 static_cast<unsigned long>(seconds), cycles, subject == nullptr ? "" : subject);
    bool ok = std::fflush(file) == 0;
    if (!ok) ESP_LOGW(kTag, "focus flush failed errno=%d", errno);
    (void)fsync(fileno(file));
    if (std::fclose(file) != 0) {
        ESP_LOGW(kTag, "focus close failed errno=%d", errno);
        ok = false;
    }
    return ok ? ESP_OK : ESP_FAIL;
}

size_t list_reader_files(ReaderEntry* entries, size_t capacity) {
    if (entries == nullptr || capacity == 0 || !board::sd_mounted()) return 0;
    SdGuard guard;
    if (!guard.locked()) return 0;
    DIR* directory = opendir("/sdcard/assets/books");
    if (directory == nullptr) return 0;
    size_t count = 0;
    while (count < capacity) {
        dirent* entry = readdir(directory);
        if (entry == nullptr) break;
        if (std::strlen(entry->d_name) >= sizeof(entries[count].name)) continue;
        bool markdown = false;
        if (!supported_reader_file(entry->d_name, &markdown)) continue;
        ReaderEntry& output = entries[count];
        std::memcpy(output.name, entry->d_name, std::strlen(entry->d_name) + 1);
        output.markdown = markdown;
        char path[192]{};
        std::snprintf(path, sizeof(path), "/sdcard/assets/books/%s", output.name);
        struct stat info{};
        output.size = stat(path, &info) == 0 ? info.st_size : 0;
        ++count;
    }
    closedir(directory);
    return count;
}

size_t list_audio_files(AudioEntry* entries, size_t capacity) {
    if (entries == nullptr || capacity == 0 || !board::sd_mounted()) return 0;
    SdGuard guard;
    if (!guard.locked()) return 0;
    DIR* directory = opendir("/sdcard/assets/audio");
    if (directory == nullptr) return 0;
    size_t count = 0;
    while (count < capacity) {
        dirent* entry = readdir(directory);
        if (entry == nullptr) break;
        const size_t length = std::strlen(entry->d_name);
        if (length < 5 || length >= sizeof(entries[count].name)) continue;
        const char* extension = entry->d_name + length - 4;
        const bool mp3 = strcasecmp(extension, ".mp3") == 0;
        if (!mp3 && strcasecmp(extension, ".wav") != 0) continue;
        AudioEntry& output = entries[count];
        std::memcpy(output.name, entry->d_name, length + 1);
        output.mp3 = mp3;
        char path[sizeof("/sdcard/assets/audio/") + sizeof(output.name)]{};
        std::snprintf(path, sizeof(path), "/sdcard/assets/audio/%s", output.name);
        struct stat info{};
        output.size = stat(path, &info) == 0 ? info.st_size : 0;
        ++count;
    }
    closedir(directory);
    return count;
}

esp_err_t read_page(const char* relative_path, uint32_t offset, char* output,
                    size_t capacity, uint32_t* next_offset, bool* eof) {
    if (relative_path == nullptr || output == nullptr || capacity < 2 || next_offset == nullptr ||
        eof == nullptr || std::strstr(relative_path, "..") != nullptr || relative_path[0] == '/') {
        return ESP_ERR_INVALID_ARG;
    }
    bool markdown = false;
    if (!supported_reader_file(relative_path, &markdown)) return ESP_ERR_NOT_SUPPORTED;
    SdGuard guard;
    if (!guard.locked()) return ESP_ERR_NOT_FOUND;
    char path[224]{};
    std::snprintf(path, sizeof(path), "/sdcard/assets/books/%s", relative_path);
    FILE* file = std::fopen(path, "rb");
    if (file == nullptr) return ESP_ERR_NOT_FOUND;
    if (std::fseek(file, offset, SEEK_SET) != 0) { std::fclose(file); return ESP_FAIL; }
    size_t length = std::fread(output, 1, capacity - 1, file);
    if (length > 0 && std::feof(file) == 0) {
        size_t start = length - 1;
        while (start > 0 && (static_cast<uint8_t>(output[start]) & 0xC0U) == 0x80U) --start;
        const uint8_t lead = static_cast<uint8_t>(output[start]);
        const size_t expected = (lead & 0x80U) == 0 ? 1 : (lead & 0xE0U) == 0xC0U ? 2 :
                                (lead & 0xF0U) == 0xE0U ? 3 : (lead & 0xF8U) == 0xF0U ? 4 : 1;
        if (length - start < expected) length = start;
    }
    output[length] = '\0';
    *eof = std::feof(file) != 0;
    *next_offset = offset + length;
    std::fclose(file);
    if (markdown) {
        for (size_t read = 0, write = 0; read <= length; ++read) {
            const char value = output[read];
            if (value == '#' || value == '*' || value == '`') continue;
            output[write++] = value;
        }
    }
    return ESP_OK;
}

}  // namespace dormhub::storage
