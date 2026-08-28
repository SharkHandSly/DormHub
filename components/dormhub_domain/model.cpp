#include "dormhub/model.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>

#include "esp_crc.h"
#include "esp_log.h"
#include "nvs.h"

namespace dormhub {
namespace {

constexpr char kTag[] = "model";
constexpr char kNamespace[] = "dormhub";
constexpr char kStateKey[] = "state_v1";
constexpr uint32_t kMagic = 0x44485542;  // DHUB
constexpr uint16_t kSchema = 1;

uint32_t calculate_crc(const PersistentState& state) {
    return esp_crc32_le(0, reinterpret_cast<const uint8_t*>(&state),
                        offsetof(PersistentState, crc32));
}

void copy_text(char* destination, size_t size, const char* source) {
    std::snprintf(destination, size, "%s", source);
}

bool replace_if_equal(char* value, size_t size, const char* expected,
                      const char* replacement) {
    if (std::strcmp(value, expected) != 0) return false;
    copy_text(value, size, replacement);
    return true;
}

bool localize_starter_data(PersistentState& state) {
    bool changed = false;
    constexpr const char* old_names[]{"Mathematics", "Computer Systems", "English",
                                      "Physics", "Project Studio"};
    constexpr const char* new_names[]{"数学", "计算机系统", "英语", "物理", "项目实践"};
    for (size_t i = 0; i < 5 && i < state.course_count; ++i) {
        changed |= replace_if_equal(state.courses[i].name,
                                    sizeof(state.courses[i].name), old_names[i],
                                    new_names[i]);
    }
    if (state.course_count > 3) {
        changed |= replace_if_equal(state.courses[3].room,
                                    sizeof(state.courses[3].room), "Lab 2", "实验室2");
    }
    if (state.course_count > 4) {
        changed |= replace_if_equal(state.courses[4].room,
                                    sizeof(state.courses[4].room), "Studio", "工作室");
    }
    if (state.task_count > 0) {
        changed |= replace_if_equal(state.tasks[0].title,
                                    sizeof(state.tasks[0].title),
                                    "Review today's notes", "复习今日课堂笔记");
    }
    if (state.task_count > 1) {
        changed |= replace_if_equal(state.tasks[1].title,
                                    sizeof(state.tasks[1].title),
                                    "Prepare tomorrow's class", "准备明日课程");
    }
    return changed;
}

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
    // 2026-08-31 00:00 local time. It is editable by future Phase 2 sync.
    state_.semester_start_epoch = 1788105600;
    state_.course_count = 5;
    constexpr const char* names[]{"数学", "计算机系统", "英语", "物理", "项目实践"};
    constexpr const char* rooms[]{"A201", "B305", "C102", "实验室2", "工作室"};
    constexpr uint8_t weekdays[]{1, 2, 3, 4, 5};
    for (size_t i = 0; i < state_.course_count; ++i) {
        copy_text(state_.courses[i].name, sizeof(state_.courses[i].name), names[i]);
        copy_text(state_.courses[i].room, sizeof(state_.courses[i].room), rooms[i]);
        state_.courses[i].weekday = weekdays[i];
        state_.courses[i].start_minute = 8 * 60 + 30;
        state_.courses[i].end_minute = 10 * 60;
        state_.courses[i].week_mask = 0x000FFFFF;
        state_.courses[i].enabled = 1;
    }
    state_.task_count = 2;
    copy_text(state_.tasks[0].title, sizeof(state_.tasks[0].title), "复习今日课堂笔记");
    state_.tasks[0].priority = 2;
    copy_text(state_.tasks[1].title, sizeof(state_.tasks[1].title), "准备明日课程");
    state_.tasks[1].priority = 1;
    state_.focus.work_minutes = 25;
    state_.focus.break_minutes = 5;
    state_.focus.remaining_seconds = 25 * 60;
    state_.focus.status = FocusStatus::kIdle;
    state_.crc32 = calculate_crc(state_);
}

esp_err_t Model::initialize() {
    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(kNamespace, NVS_READONLY, &handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        load_defaults();
        ESP_LOGI(kTag, "No saved state; installed Phase 1 starter data");
        return save();
    }
    if (result != ESP_OK) return result;
    size_t size = sizeof(state_);
    result = nvs_get_blob(handle, kStateKey, &state_, &size);
    nvs_close(handle);
    const bool valid = result == ESP_OK && size == sizeof(state_) &&
                       state_.magic == kMagic && state_.schema_version == kSchema &&
                       state_.size == sizeof(state_) && state_.crc32 == calculate_crc(state_);
    if (!valid) {
        ESP_LOGW(kTag, "Saved state absent or invalid (%s); recovering defaults",
                 esp_err_to_name(result));
        load_defaults();
        return save();
    }
    if (localize_starter_data(state_)) {
        ESP_LOGI(kTag, "Localized the bundled starter schedule and tasks");
        const esp_err_t save_result = save();
        if (save_result != ESP_OK) return save_result;
    }
    ESP_LOGI(kTag, "Persistent state restored: courses=%u tasks=%u alarms=%u",
             state_.course_count, state_.task_count, state_.alarm_count);
    return ESP_OK;
}

esp_err_t Model::save() {
    state_.crc32 = calculate_crc(state_);
    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(kNamespace, NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_blob(handle, kStateKey, &state_, sizeof(state_));
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result;
}

int Model::semester_week(time_t now) const {
    if (now < state_.semester_start_epoch) return 1;
    const int week = static_cast<int>((now - state_.semester_start_epoch) / (7 * 86400)) + 1;
    return std::clamp(week, 1, 32);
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
        const int course_week = std::min(32, week +
            ((local.tm_wday + day_delta) >= 7 ? 1 : 0));
        if (course.enabled == 0 ||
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
    for (uint8_t i = 0; i < state_.task_count; ++i) {
        if (state_.tasks[i].completed == 0) return i;
    }
    return state_.task_count == 0 ? -1 : 0;
}

esp_err_t Model::toggle_next_task() {
    const int index = next_task_index();
    if (index < 0) return ESP_ERR_NOT_FOUND;
    state_.tasks[index].completed ^= 1U;
    return save();
}

esp_err_t Model::create_or_cancel_quick_alarm(time_t now) {
    if (state_.alarm_count > 0 && state_.alarms[0].enabled != 0 &&
        state_.alarms[0].one_shot_epoch > now) {
        state_.alarms[0].enabled = 0;
        return save();
    }
    if (state_.alarm_count == 0) state_.alarm_count = 1;
    state_.alarms[0] = {};
    state_.alarms[0].one_shot_epoch = now + 60;
    state_.alarms[0].enabled = 1;
    return save();
}

bool Model::check_alarm(time_t now, const std::tm& local) {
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

void Model::dismiss_alarm() { active_alarm_ = -1; }

esp_err_t Model::toggle_focus() {
    auto& focus = state_.focus;
    if (focus.status == FocusStatus::kIdle) {
        focus.status = FocusStatus::kRunning;
        focus.remaining_seconds = focus.work_minutes * 60;
    } else if (focus.status == FocusStatus::kRunning || focus.status == FocusStatus::kBreak) {
        focus.status = FocusStatus::kPaused;
    } else {
        focus.status = FocusStatus::kRunning;
    }
    return save();
}

esp_err_t Model::stop_focus() {
    auto& focus = state_.focus;
    focus.status = FocusStatus::kIdle;
    focus.remaining_seconds = focus.work_minutes * 60;
    return save();
}

bool Model::tick_focus(uint32_t elapsed_seconds) {
    auto& focus = state_.focus;
    if (focus.status != FocusStatus::kRunning && focus.status != FocusStatus::kBreak) return false;
    if (focus.status == FocusStatus::kRunning) focus.today_focus_seconds += elapsed_seconds;
    if (focus.remaining_seconds > elapsed_seconds) {
        focus.remaining_seconds -= elapsed_seconds;
        return false;
    }
    if (focus.status == FocusStatus::kRunning) {
        ++focus.completed_cycles;
        focus.status = FocusStatus::kBreak;
        focus.remaining_seconds = focus.break_minutes * 60;
    } else {
        focus.status = FocusStatus::kRunning;
        focus.remaining_seconds = focus.work_minutes * 60;
    }
    (void)save();
    return true;
}

}  // namespace dormhub
