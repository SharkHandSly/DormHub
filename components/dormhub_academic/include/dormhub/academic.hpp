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

struct TaskSummary {
    uint8_t today;
    uint8_t tomorrow;
    uint8_t this_week;
    uint8_t overdue;
    uint8_t exams;
    int next_index;
};

CourseOccurrence next_course(time_t now, const std::tm& local);
CourseOccurrence tomorrow_first_course(time_t now, const std::tm& local);
TaskSummary summarize_tasks(time_t now, const std::tm& local);
bool course_reminder_due(const CourseOccurrence& occurrence);

}  // namespace dormhub::academic
