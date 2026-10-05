#pragma once

#include <cstdint>
#include <ctime>

#include "dormhub/model.hpp"

namespace dormhub::academic {

struct CourseOccurrence {
    Course course;
    time_t start_epoch;
    time_t end_epoch;
    int32_t minutes_until;
    bool temporary_change;
    bool valid;
};

constexpr size_t kMaxDayCourses = kMaxCourses + kMaxCourseExceptions;

// Resolve the actual date, including semester/parity, whole-day calendar rules
// and per-course exceptions. The caller owns the buffer; results are sorted.
size_t day_courses(const PersistentState& state, time_t date,
                   CourseOccurrence* output, size_t capacity);
size_t day_courses(time_t date, CourseOccurrence* output, size_t capacity);

struct TaskSummary {
    uint8_t today;
    uint8_t tomorrow;
    uint8_t this_week;
    uint8_t overdue;
    uint8_t exams;
    int next_index;
};

CourseOccurrence next_course(time_t now, const std::tm& local);
CourseOccurrence current_course(time_t now, const std::tm& local);
CourseOccurrence tomorrow_first_course(time_t now, const std::tm& local);
TaskSummary summarize_tasks(time_t now, const std::tm& local);
bool course_reminder_due(const CourseOccurrence& occurrence);

}  // namespace dormhub::academic
