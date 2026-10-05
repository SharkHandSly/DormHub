#include "dormhub/management.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "cJSON.h"
#include "dormhub/model.hpp"

namespace dormhub::web {
namespace {
constexpr int64_t kLastEpoch = 4102444800LL;
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
using State = std::unique_ptr<PersistentState, decltype(&std::free)>;

const cJSON* field(const cJSON* object, const char* key) {
    return cJSON_GetObjectItemCaseSensitive(object, key);
}
bool number(const cJSON* object, const char* key, int64_t low, int64_t high,
            int64_t fallback, int64_t& result) {
    const auto* value = field(object, key);
    if (value == nullptr) { result = fallback; return true; }
    if (!cJSON_IsNumber(value) || !std::isfinite(value->valuedouble) ||
        std::floor(value->valuedouble) != value->valuedouble ||
        value->valuedouble < static_cast<double>(low) ||
        value->valuedouble > static_cast<double>(high)) return false;
    result = static_cast<int64_t>(value->valuedouble);
    return true;
}
template<class T> bool integer(const cJSON* object, const char* key,
                              int64_t low, int64_t high, T& result) {
    int64_t value;
    if (!number(object, key, low, high, static_cast<int64_t>(result), value)) return false;
    result = static_cast<T>(value);
    return true;
}
bool text(const cJSON* object, const char* key, char* output, size_t capacity) {
    const auto* value = field(object, key);
    if (value == nullptr) return true;
    if (!cJSON_IsString(value) || value->valuestring == nullptr ||
        std::strlen(value->valuestring) >= capacity) return false;
    std::snprintf(output, capacity, "%s", value->valuestring);
    return true;
}
bool flag(const cJSON* object, const char* key, uint8_t& result) {
    const auto* value = field(object, key);
    if (value == nullptr) return true;
    if (!cJSON_IsBool(value)) return false;
    result = cJSON_IsTrue(value);
    return true;
}
bool course_record(const cJSON* record, Course& value) {
    return cJSON_IsObject(record) &&
        text(record, "name", value.name, sizeof(value.name)) && value.name[0] != '\0' &&
        text(record, "room", value.room, sizeof(value.room)) &&
        text(record, "teacher", value.teacher, sizeof(value.teacher)) &&
        integer(record, "weekday", 0, 6, value.weekday) &&
        integer(record, "start_minute", 0, 1439, value.start_minute) &&
        integer(record, "end_minute", 1, 1440, value.end_minute) &&
        integer(record, "week_mask", 1, 0xffffffffLL, value.week_mask) &&
        integer(record, "parity", 0, 2, value.parity) &&
        integer(record, "remind_minutes", 0, 180, value.remind_minutes) &&
        flag(record, "enabled", value.enabled) && course_in_range(value);
}
bool task_record(const cJSON* record, TaskItem& value) {
    return cJSON_IsObject(record) &&
        text(record, "title", value.title, sizeof(value.title)) && value.title[0] != '\0' &&
        text(record, "description", value.description, sizeof(value.description)) &&
        text(record, "course", value.course, sizeof(value.course)) &&
        integer(record, "due", 0, kLastEpoch, value.due_epoch) &&
        integer(record, "reminder", 0, kLastEpoch, value.reminder_epoch) &&
        integer(record, "type", 0, 3, value.type) &&
        integer(record, "priority", 0, 3, value.priority) &&
        integer(record, "repeat", 0, 4, value.repeat) &&
        (value.repeat == RepeatRule::kNone || value.due_epoch > 0) && task_in_range(value);
}
bool alarm_record(const cJSON* record, AlarmItem& value) {
    return cJSON_IsObject(record) &&
        text(record, "title", value.title, sizeof(value.title)) && value.title[0] != '\0' &&
        integer(record, "one_shot", 0, kLastEpoch, value.one_shot_epoch) &&
        integer(record, "minute", 0, 1439, value.minute_of_day) &&
        integer(record, "weekdays", 0, 127, value.weekday_mask) &&
        integer(record, "snooze", 1, 60, value.snooze_minutes) &&
        integer(record, "type", 0, 2, value.type) &&
        flag(record, "enabled", value.enabled) && flag(record, "gradual", value.gradual_volume) &&
        (!value.enabled || value.weekday_mask != 0 || value.one_shot_epoch > 0) && alarm_in_range(value);
}
bool exception_record(const cJSON* record, CourseException& value) {
    return cJSON_IsObject(record) &&
        text(record, "course", value.course_name, sizeof(value.course_name)) &&
        text(record, "room", value.room, sizeof(value.room)) &&
        integer(record, "date", 1, kLastEpoch, value.date_epoch) &&
        integer(record, "course_id", 0, 255, value.course_id) &&
        integer(record, "weekday", 0, 6, value.weekday) &&
        integer(record, "start_minute", 0, 1439, value.start_minute) &&
        integer(record, "end_minute", 0, 1440, value.end_minute) &&
        integer(record, "type", 0, 2, value.type) && flag(record, "enabled", value.enabled) &&
        (value.course_id != 0 || value.course_name[0] != '\0') &&
        course_exception_in_range(value);
}
bool calendar_record(const cJSON* record, CalendarRule& value) {
    return cJSON_IsObject(record) &&
        integer(record, "start_date", 1, kLastEpoch, value.start_date) &&
        integer(record, "end_date", 1, kLastEpoch, value.end_date) &&
        integer(record, "source_date", 0, kLastEpoch, value.source_date) &&
        integer(record, "type", 0, 1, value.type);
}
bool settings_record(const cJSON* record, DeviceSettings& value) {
    return cJSON_IsObject(record) &&
        text(record, "device_name", value.device_name, sizeof(value.device_name)) &&
        text(record, "wifi_ssid", value.wifi_ssid, sizeof(value.wifi_ssid)) &&
        text(record, "wifi_password", value.wifi_password, sizeof(value.wifi_password)) &&
        text(record, "web_password", value.web_password, sizeof(value.web_password)) &&
        integer(record, "quiet_start", 0, 1439, value.quiet_start_minute) &&
        integer(record, "quiet_end", 0, 1439, value.quiet_end_minute) &&
        integer(record, "volume", 0, 100, value.volume_percent) &&
        integer(record, "idle_timeout", 0, 65535, value.idle_timeout_seconds) &&
        integer(record, "sleep_timeout", 0, 65535, value.sleep_timeout_seconds) &&
        flag(record, "muted", value.muted) && flag(record, "do_not_disturb", value.do_not_disturb) &&
        flag(record, "softap", value.softap_enabled);
}
class Guard {
public:
    explicit Guard(Model& model) : model_(model), result_(model.lock()) {}
    ~Guard() { if (result_ == ESP_OK) model_.unlock(); }
    esp_err_t result() const { return result_; }
private:
    Model& model_;
    esp_err_t result_;
};

esp_err_t apply(const cJSON* request) {
    const auto* collection = field(request, "collection");
    const auto* operation = field(request, "operation");
    const auto* record = field(request, "record");
    if (!cJSON_IsString(collection) || !cJSON_IsString(operation)) return ESP_ERR_INVALID_ARG;
    const char* name = collection->valuestring;
    const char* op = operation->valuestring;
    const bool add = std::strcmp(op, "add") == 0;
    const bool update = std::strcmp(op, "update") == 0;
    const bool remove = std::strcmp(op, "delete") == 0;
    uint8_t id = 0;
    if (!integer(request, "id", 0, 255, id)) return ESP_ERR_INVALID_ARG;
    Model& model = Model::instance();
    Guard guard(model);
    if (guard.result() != ESP_OK) return guard.result();
    const auto& live = model.state();
    if (std::strcmp(name, "courses") == 0) {
        if (std::strcmp(op, "batch") == 0) {
            const auto* records = field(request, "records");
            uint8_t replace = 0;
            if (!cJSON_IsArray(records) || !flag(request, "replace", replace)) return ESP_ERR_INVALID_ARG;
            const int count = cJSON_GetArraySize(records);
            if (count <= 0 || count + (replace ? 0 : live.course_count) > static_cast<int>(kMaxCourses))
                return ESP_ERR_INVALID_SIZE;
            State candidate(static_cast<PersistentState*>(std::malloc(sizeof(PersistentState))), &std::free);
            if (!candidate) return ESP_ERR_NO_MEM;
            *candidate = live;
            if (replace) { candidate->course_count = 0; candidate->course_exception_count = 0; }
            const cJSON* row;
            cJSON_ArrayForEach(row, records) {
                Course value{};
                value.enabled = 1; value.week_mask = 0xffffffffU; value.remind_minutes = 10;
                if (!course_record(row, value)) return ESP_ERR_INVALID_ARG;
                candidate->courses[candidate->course_count++] = value;
            }
            return model.replace(*candidate, true);
        }
        int index = -1;
        for (uint8_t i = 0; i < live.course_count; ++i) if (id && live.courses[i].id == id) index = i;
        if (!add && index < 0) return ESP_ERR_NOT_FOUND;
        if (remove) return model.remove_course(index);
        if (!add && !update) return ESP_ERR_INVALID_ARG;
        Course value{};
        if (update) value = live.courses[index];
        else { value.enabled = 1; value.week_mask = 0xffffffffU; value.remind_minutes = 10; }
        if (!course_record(record, value)) return ESP_ERR_INVALID_ARG;
        return add ? model.add_course(value) : model.update_course(index, value);
    }
    if (std::strcmp(name, "tasks") == 0) {
        const int index = model.task_index_by_id(id);
        if (!add && index < 0) return ESP_ERR_NOT_FOUND;
        if (remove) return model.remove_task(index);
        if (std::strcmp(op, "complete") == 0 || std::strcmp(op, "reopen") == 0) {
            int64_t expected_due = live.tasks[index].due_epoch;
            if (record && !number(record, "expected_due", 0, kLastEpoch, expected_due, expected_due)) return ESP_ERR_INVALID_ARG;
            if (expected_due != live.tasks[index].due_epoch) return ESP_ERR_INVALID_STATE;
            return model.set_task_completed(id, std::strcmp(op, "complete") == 0);
        }
        if (!add && !update) return ESP_ERR_INVALID_ARG;
        TaskItem value{};
        if (update) value = live.tasks[index]; else value.priority = 1;
        const int64_t old_reminder = value.reminder_epoch;
        if (!task_record(record, value)) return ESP_ERR_INVALID_ARG;
        if (value.reminder_epoch != old_reminder) value.reminder_fired = 0;
        return add ? model.add_task(value) : model.update_task(index, value);
    }
    if (std::strcmp(name, "alarms") == 0) {
        const int index = model.alarm_index_by_id(id);
        if (!add && index < 0) return ESP_ERR_NOT_FOUND;
        if (remove) return model.remove_alarm(index);
        if (!add && !update) return ESP_ERR_INVALID_ARG;
        AlarmItem value{};
        if (update) value = live.alarms[index];
        else { value.enabled = 1; value.snooze_minutes = 5; }
        const auto before = value;
        if (!alarm_record(record, value)) return ESP_ERR_INVALID_ARG;
        if (before.minute_of_day != value.minute_of_day || before.one_shot_epoch != value.one_shot_epoch ||
            before.weekday_mask != value.weekday_mask || before.enabled != value.enabled) value.fired_latch = 0;
        return add ? model.add_alarm(value) : model.update_alarm(index, value);
    }
    if (std::strcmp(name, "calendar_rules") == 0) {
        int index = -1;
        for (uint8_t i = 0; i < live.calendar_rule_count; ++i) if (id && live.calendar_rules[i].id == id) index = i;
        if (!add && index < 0) return ESP_ERR_NOT_FOUND;
        if (remove) return model.remove_calendar_rule(index);
        if (!add && !update) return ESP_ERR_INVALID_ARG;
        CalendarRule value{};
        if (update) value = live.calendar_rules[index];
        if (!calendar_record(record, value)) return ESP_ERR_INVALID_ARG;
        return add ? model.add_calendar_rule(value) : model.update_calendar_rule(index, value);
    }
    if (std::strcmp(name, "course_exceptions") == 0) {
        size_t index = 0;
        if (!add && field(request, "index") == nullptr) return ESP_ERR_INVALID_ARG;
        if (!integer(request, "index", 0, kMaxCourseExceptions - 1, index)) return ESP_ERR_INVALID_ARG;
        if (!add && index >= live.course_exception_count) return ESP_ERR_NOT_FOUND;
        CourseException value{};
        if (update) value = live.course_exceptions[index]; else value.enabled = 1;
        if (!remove && !exception_record(record, value)) return ESP_ERR_INVALID_ARG;
        if (!remove && value.course_id != 0) {
            bool exists = false;
            for (uint8_t i = 0; i < live.course_count; ++i) exists = exists || live.courses[i].id == value.course_id;
            if (!exists) return ESP_ERR_NOT_FOUND;
        }
        if (add) return model.add_course_exception(value);
        if (!update && !remove) return ESP_ERR_INVALID_ARG;
        State candidate(static_cast<PersistentState*>(std::malloc(sizeof(PersistentState))), &std::free);
        if (!candidate) return ESP_ERR_NO_MEM;
        *candidate = live;
        if (update) candidate->course_exceptions[index] = value;
        else {
            for (size_t i = index + 1; i < candidate->course_exception_count; ++i)
                candidate->course_exceptions[i - 1] = candidate->course_exceptions[i];
            candidate->course_exceptions[--candidate->course_exception_count] = {};
        }
        return model.replace(*candidate, true);
    }
    if (std::strcmp(name, "settings") == 0 && update) {
        auto value = live.settings;
        if (!settings_record(record, value)) return ESP_ERR_INVALID_ARG;
        return model.set_settings(value);
    }
    if (std::strcmp(name, "semester") == 0 && update) {
        State candidate(static_cast<PersistentState*>(std::malloc(sizeof(PersistentState))), &std::free);
        if (!candidate) return ESP_ERR_NO_MEM;
        *candidate = live;
        auto& value = candidate->semester;
        if (!cJSON_IsObject(record) || !integer(record, "start", 1, kLastEpoch, value.start_epoch) ||
            !integer(record, "end", 1, kLastEpoch, value.end_epoch) || value.end_epoch <= value.start_epoch ||
            !integer(record, "weeks", 1, 32, value.total_weeks)) return ESP_ERR_INVALID_ARG;
        return model.replace(*candidate, true);
    }
    if (std::strcmp(name, "focus") == 0) {
        if (!cJSON_IsObject(record)) return ESP_ERR_INVALID_ARG;
        if (std::strcmp(op, "resolve") == 0) {
            uint8_t completed = 0;
            if (field(record, "completed") == nullptr || !flag(record, "completed", completed)) return ESP_ERR_INVALID_ARG;
            uint8_t task_id = live.focus.pending_task_id;
            int64_t expected_due = live.focus.pending_task_due_epoch;
            if (!integer(record, "task_id", 0, 255, task_id) ||
                !number(record, "expected_due", 0, kLastEpoch, expected_due, expected_due)) return ESP_ERR_INVALID_ARG;
            if (task_id != live.focus.pending_task_id || expected_due != live.focus.pending_task_due_epoch)
                return ESP_ERR_INVALID_STATE;
            return model.confirm_focus_task(completed != 0);
        }
        if (std::strcmp(op, "start") == 0) {
            uint8_t task_id = 0;
            uint16_t work = 25, rest = 5;
            char subject[48] = "自主学习";
            if (!integer(record, "task_id", 0, 255, task_id) ||
                !integer(record, "work_minutes", 1, kMaxFocusWorkMinutes, work) ||
                !integer(record, "break_minutes", 1, kMaxFocusBreakMinutes, rest) ||
                !text(record, "subject", subject, sizeof(subject))) return ESP_ERR_INVALID_ARG;
            return task_id ? model.start_task_focus(task_id, work, rest) : model.start_focus(work, rest, subject);
        }
    }
    return ESP_ERR_INVALID_ARG;
}
}

esp_err_t apply_management_json(const char* json, size_t length,
                                char* error, size_t error_capacity) {
    Json root(json && length ? cJSON_ParseWithLength(json, length) : nullptr, &cJSON_Delete);
    const esp_err_t result = cJSON_IsObject(root.get()) ? apply(root.get()) : ESP_ERR_INVALID_ARG;
    if (error && error_capacity) {
        const char* message = result == ESP_OK ? "已保存" :
            result == ESP_ERR_NOT_FOUND ? "记录已删除，请刷新后重试" :
            result == ESP_ERR_INVALID_STATE ? "当前状态已变化，请刷新并处理正在进行的专注或待确认作业" :
            result == ESP_ERR_INVALID_SIZE ? "记录数量超出设备容量" :
            result == ESP_ERR_NO_MEM ? "设备容量或内存不足" :
            result == ESP_ERR_TIMEOUT ? "设备忙，请稍后重试" :
            result == ESP_ERR_INVALID_ARG ? "字段、日期或重复规则无效，请检查输入" : "保存失败，请重试";
        std::snprintf(error, error_capacity, "%s", message);
    }
    return result;
}
}
