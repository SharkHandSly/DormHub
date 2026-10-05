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

using Visitor = void (*)(const CourseOccurrence&, void*);

void visit_day(const PersistentState& state, time_t date, Visitor visitor, void* context) {
    std::tm local{};
    localtime_r(&date, &local);
    date = midnight(local);
    time_t source_date = date;
    bool calendar_changed = false;
    // Holidays take precedence over swaps and individual make-up lessons.
    for (uint8_t i = 0; i < state.calendar_rule_count; ++i) {
        const auto& rule = state.calendar_rules[i];
        std::tm first{}, last{};
        const time_t start = static_cast<time_t>(rule.start_date);
        const time_t end = static_cast<time_t>(rule.end_date);
        localtime_r(&start, &first);
        localtime_r(&end, &last);
        if (rule.type == CalendarRuleType::kHoliday &&
            date >= midnight(first) && date <= midnight(last)) return;
    }
    for (uint8_t i = 0; i < state.calendar_rule_count; ++i) {
        const auto& rule = state.calendar_rules[i];
        if (rule.type != CalendarRuleType::kSwap) continue;
        if (same_day(rule.start_date, date)) source_date = rule.source_date;
        else if (same_day(rule.source_date, date)) source_date = rule.start_date;
        else continue;
        calendar_changed = true;
        break; // A date may participate in only one swap; Model validates this.
    }
    std::tm source_local{};
    localtime_r(&source_date, &source_local);
    const int week = logic::semester_week(source_date, state.semester.start_epoch,
                                          state.semester.end_epoch, state.semester.total_weeks);
    for (uint8_t i = 0; week > 0 && i < state.course_count; ++i) {
        Course candidate = state.courses[i];
        if (candidate.weekday != source_local.tm_wday || !course_runs(candidate, week)) continue;
        bool cancelled = false;
        bool changed = calendar_changed;
        for (uint8_t j = 0; j < state.course_exception_count; ++j) {
            const CourseException& exception = state.course_exceptions[j];
            if (exception.enabled == 0 || !same_day(exception.date_epoch, date) ||
                (exception.course_id != 0 ? exception.course_id != candidate.id
                                          : std::strcmp(exception.course_name, candidate.name) != 0)) continue;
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
        candidate.weekday = local.tm_wday;
        visitor({candidate, date + candidate.start_minute * 60,
                 date + candidate.end_minute * 60, 0, changed, true}, context);
    }
    for (uint8_t i = 0; i < state.course_exception_count; ++i) {
        const auto& exception = state.course_exceptions[i];
        if (exception.enabled == 0 || exception.type != CourseExceptionType::kMakeup ||
            !same_day(exception.date_epoch, date)) continue;
        Course candidate{};
        candidate.remind_minutes = 10;
        for (uint8_t j = 0; exception.course_id != 0 && j < state.course_count; ++j) {
            if (state.courses[j].id == exception.course_id) candidate = state.courses[j];
        }
        std::snprintf(candidate.name, sizeof(candidate.name), "%s", exception.course_name);
        std::snprintf(candidate.room, sizeof(candidate.room), "%s", exception.room);
        candidate.start_minute = exception.start_minute;
        candidate.end_minute = exception.end_minute;
        candidate.weekday = local.tm_wday;
        candidate.enabled = 1;
        visitor({candidate, date + candidate.start_minute * 60,
                 date + candidate.end_minute * 60, 0, true, true}, context);
    }
}

bool before(const CourseOccurrence& left, const CourseOccurrence& right) {
    if (left.start_epoch != right.start_epoch) return left.start_epoch < right.start_epoch;
    if (left.end_epoch != right.end_epoch) return left.end_epoch < right.end_epoch;
    return left.course.id < right.course.id;
}

struct Search {
    time_t now;
    bool current;
    CourseOccurrence best{};
};

void select_course(const CourseOccurrence& occurrence, void* context) {
    auto& search = *static_cast<Search*>(context);
    if (search.current ? (occurrence.start_epoch > search.now || occurrence.end_epoch <= search.now)
                       : occurrence.start_epoch < search.now) return;
    if (!search.best.valid || before(occurrence, search.best)) {
        search.best = occurrence;
        search.best.minutes_until = search.current ? 0 :
            static_cast<int32_t>((occurrence.start_epoch - search.now + 59) / 60);
    }
}

CourseOccurrence find(time_t now, const std::tm& local, int first_day, int last_day,
                      bool current = false) {
    Model& model = Model::instance();
    if (model.lock() != ESP_OK) return {};
    Search search{now, current, {}};
    const time_t today = midnight(local);
    for (int day_delta = first_day; day_delta <= last_day && !search.best.valid; ++day_delta) {
        visit_day(model.state(), today + static_cast<time_t>(day_delta) * 86400,
                  select_course, &search);
    }
    model.unlock();
    return search.best;
}

}  // namespace

size_t day_courses(const PersistentState& state, time_t date,
                   CourseOccurrence* output, size_t capacity) {
    if (output == nullptr || capacity == 0) return 0;
    struct List { CourseOccurrence* output; size_t capacity; size_t count; } list{output, capacity, 0};
    visit_day(state, date, [](const CourseOccurrence& occurrence, void* context) {
        auto& result = *static_cast<List*>(context);
        size_t position = 0;
        while (position < result.count && !before(occurrence, result.output[position])) ++position;
        if (position >= result.capacity) return;
        const size_t last = std::min(result.count, result.capacity - 1);
        for (size_t i = last; i > position; --i) result.output[i] = result.output[i - 1];
        result.output[position] = occurrence;
        if (result.count < result.capacity) ++result.count;
    }, &list);
    return list.count;
}

size_t day_courses(time_t date, CourseOccurrence* output, size_t capacity) {
    Model& model = Model::instance();
    if (model.lock() != ESP_OK) return 0;
    const size_t count = day_courses(model.state(), date, output, capacity);
    model.unlock();
    return count;
}

CourseOccurrence next_course(time_t now, const std::tm& local) {
    return find(now, local, 0, 32 * 7);
}

CourseOccurrence current_course(time_t now, const std::tm& local) {
    return find(now, local, 0, 0, true);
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
