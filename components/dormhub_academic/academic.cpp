#include "dormhub/academic.hpp"
#include "dormhub/domain_logic.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace dormhub::academic {
namespace {

time_t midnight(std::tm local) {
    local.tm_hour = 0;
    local.tm_min = 0;
    local.tm_sec = 0;
    local.tm_isdst = 0;
    return mktime(&local);
}

bool same_day(time_t left, time_t right) {
    std::tm a{};
    std::tm b{};
    localtime_r(&left, &a);
    localtime_r(&right, &b);
    return a.tm_year == b.tm_year && a.tm_yday == b.tm_yday;
}

bool course_runs(const Course& course, int week) {
    if (course.enabled == 0 || week < 1 || week > 32 ||
        (course.week_mask & (1UL << (week - 1))) == 0) return false;
    return course.parity == WeekParity::kEvery ||
           (course.parity == WeekParity::kOdd && (week & 1) != 0) ||
           (course.parity == WeekParity::kEven && (week & 1) == 0);
}

CourseOccurrence find(time_t now, const std::tm& local, int first_day, int last_day) {
    Model& model = Model::instance();
    if (model.lock() != ESP_OK) return {};
    const PersistentState& state = model.state();
    CourseOccurrence best{};
    const time_t today = midnight(local);
    for (int day_delta = first_day; day_delta <= last_day; ++day_delta) {
        const time_t date = today + static_cast<time_t>(day_delta) * 86400;
        std::tm candidate_local{};
        localtime_r(&date, &candidate_local);
        const int week = Model::instance().semester_week(date);
        for (uint8_t i = 0; week > 0 && i < state.course_count; ++i) {
            Course candidate = state.courses[i];
            if (candidate.weekday != candidate_local.tm_wday || !course_runs(candidate, week)) continue;
            bool cancelled = false;
            bool changed = false;
            for (uint8_t j = 0; j < state.course_exception_count; ++j) {
                const CourseException& exception = state.course_exceptions[j];
                if (exception.enabled == 0 || !same_day(exception.date_epoch, date) ||
                    (exception.course_id != 0 ? exception.course_id != candidate.id
                                              : std::strcmp(exception.course_name,
                                                            candidate.name) != 0)) continue;
                if (exception.type == CourseExceptionType::kCancelled) cancelled = true;
                else if (exception.type == CourseExceptionType::kReschedule) {
                    candidate.start_minute = exception.start_minute;
                    candidate.end_minute = exception.end_minute;
                    if (exception.room[0] != '\0') {
                        std::snprintf(candidate.room, sizeof(candidate.room), "%s", exception.room);
                    }
                    changed = true;
                }
            }
            if (cancelled) continue;
            const time_t start = date + candidate.start_minute * 60;
            const time_t end = date + candidate.end_minute * 60;
            if (start < now || end <= now) continue;
            if (!best.valid || start < best.start_epoch) {
                const int32_t minutes_until = start >= now
                    ? static_cast<int32_t>((start - now + 59) / 60) : -1;
                best = {candidate, start, end, minutes_until,
                        changed, true};
            }
        }
        for (uint8_t j = 0; j < state.course_exception_count; ++j) {
            const CourseException& exception = state.course_exceptions[j];
            if (exception.enabled == 0 || exception.type != CourseExceptionType::kMakeup ||
                !same_day(exception.date_epoch, date)) continue;
            Course candidate{};
            std::snprintf(candidate.name, sizeof(candidate.name), "%s", exception.course_name);
            std::snprintf(candidate.room, sizeof(candidate.room), "%s", exception.room);
            candidate.start_minute = exception.start_minute;
            candidate.end_minute = exception.end_minute;
            candidate.weekday = candidate_local.tm_wday;
            candidate.enabled = 1;
            const time_t start = date + candidate.start_minute * 60;
            const time_t end = date + candidate.end_minute * 60;
            if (start >= now && end > now && (!best.valid || start < best.start_epoch)) {
                const int32_t minutes_until = start >= now
                    ? static_cast<int32_t>((start - now + 59) / 60) : -1;
                best = {candidate, start, end, minutes_until,
                        true, true};
            }
        }
    }
    model.unlock();
    return best;
}

}  // namespace

CourseOccurrence next_course(time_t now, const std::tm& local) {
    return find(now, local, 0, 32 * 7);
}

CourseOccurrence tomorrow_first_course(time_t now, const std::tm& local) {
    return find(now, local, 1, 1);
}

TaskSummary summarize_tasks(time_t now, const std::tm& local) {
    TaskSummary summary{};
    summary.next_index = -1;
    Model& model = Model::instance();
    if (model.lock() != ESP_OK) return summary;
    const PersistentState& state = model.state();
    const time_t today = midnight(local);
    const time_t tomorrow = today + 86400;
    const int days_until_next_monday = logic::days_until_next_monday(local.tm_wday);
    const time_t week_end = today + days_until_next_monday * 86400;
    for (uint8_t i = 0; i < state.task_count; ++i) {
        const TaskItem& task = state.tasks[i];
        if (task.status != TaskStatus::kOpen || task.completed != 0) continue;
        if (task.type == TaskType::kExam) ++summary.exams;
        if (task.due_epoch > 0 && task.due_epoch < now) ++summary.overdue;
        if (task.due_epoch >= today && task.due_epoch < tomorrow) ++summary.today;
        if (task.due_epoch >= tomorrow && task.due_epoch < tomorrow + 86400) ++summary.tomorrow;
        if (task.due_epoch >= today && task.due_epoch < week_end) ++summary.this_week;
        if (summary.next_index < 0 || task.priority > state.tasks[summary.next_index].priority ||
            (task.priority == state.tasks[summary.next_index].priority && task.due_epoch > 0 &&
             (state.tasks[summary.next_index].due_epoch == 0 ||
              task.due_epoch < state.tasks[summary.next_index].due_epoch))) {
            summary.next_index = i;
        }
    }
    model.unlock();
    return summary;
}

bool course_reminder_due(const CourseOccurrence& occurrence) {
    return occurrence.valid && occurrence.minutes_until >= 0 &&
           occurrence.minutes_until <= occurrence.course.remind_minutes;
}

}  // namespace dormhub::academic
