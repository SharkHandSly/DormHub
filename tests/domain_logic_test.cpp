#include <cassert>
#include <cstdint>

#include "dormhub/domain_logic.hpp"
#include "dormhub/model.hpp"

int main() {
    constexpr int64_t start = 1'000'000;
    constexpr int64_t week = 7 * 24 * 60 * 60;
    constexpr int64_t end = start + 18 * week;
    static_assert(dormhub::logic::semester_week(start - 1, start, end, 18) == 0);
    static_assert(dormhub::logic::semester_week(start, start, end, 18) == 1);
    static_assert(dormhub::logic::semester_week(start + week, start, end, 18) == 2);
    static_assert(dormhub::logic::semester_week(end - 1, start, end, 18) == 18);
    static_assert(dormhub::logic::semester_week(end, start, end, 18) == 0);

    assert(dormhub::logic::days_until_next_monday(0) == 1);
    assert(dormhub::logic::days_until_next_monday(1) == 7);
    assert(dormhub::logic::days_until_next_monday(6) == 2);

    assert(!dormhub::logic::task_reminder_due(99, 100, true, false, false));
    assert(dormhub::logic::task_reminder_due(100, 100, true, false, false));
    assert(!dormhub::logic::task_reminder_due(101, 100, true, false, true));
    assert(!dormhub::logic::task_reminder_due(101, 100, false, false, false));
    assert(!dormhub::logic::task_reminder_due(101, 100, true, true, false));

    // Monthly repeat: a task due late in the month must not drift forward.
    // Only the day that no longer exists gets clamped; every other day is kept.
    using dormhub::logic::CivilDate;
    using dormhub::logic::add_months_clamped;

    // The cases that used to overflow: mktime() turned 2月31日 into 3月3日.
    constexpr CivilDate jan31{2026, 1, 31};
    static_assert(add_months_clamped(jan31, 1).month == 2);
    static_assert(add_months_clamped(jan31, 1).day == 28);   // 2026 is not a leap year

    constexpr CivilDate jan31_leap{2024, 1, 31};
    static_assert(add_months_clamped(jan31_leap, 1).day == 29);

    constexpr CivilDate mar31{2026, 3, 31};
    static_assert(add_months_clamped(mar31, 1).month == 4);
    static_assert(add_months_clamped(mar31, 1).day == 30);

    constexpr CivilDate may31{2026, 5, 31};
    static_assert(add_months_clamped(may31, 1).month == 6);
    static_assert(add_months_clamped(may31, 1).day == 30);

    constexpr CivilDate aug31{2026, 8, 31};
    static_assert(add_months_clamped(aug31, 1).month == 9);
    static_assert(add_months_clamped(aug31, 1).day == 30);

    constexpr CivilDate oct31{2026, 10, 31};
    static_assert(add_months_clamped(oct31, 1).month == 11);
    static_assert(add_months_clamped(oct31, 1).day == 30);

    // Days that do exist are carried over untouched.
    constexpr CivilDate dec15{2026, 12, 15};
    static_assert(add_months_clamped(dec15, 1).year == 2027);
    static_assert(add_months_clamped(dec15, 1).month == 1);
    static_assert(add_months_clamped(dec15, 1).day == 15);

    constexpr CivilDate dec31{2026, 12, 31};
    static_assert(add_months_clamped(dec31, 1).year == 2027);
    static_assert(add_months_clamped(dec31, 1).month == 1);
    static_assert(add_months_clamped(dec31, 1).day == 31);   // January has 31 days

    constexpr CivilDate feb29{2024, 2, 29};
    static_assert(add_months_clamped(feb29, 1).month == 3);
    static_assert(add_months_clamped(feb29, 1).day == 29);

    // Year boundaries in both directions.
    constexpr CivilDate jan15{2026, 1, 15};
    static_assert(add_months_clamped(jan15, -1).year == 2025);
    static_assert(add_months_clamped(jan15, -1).month == 12);
    static_assert(add_months_clamped(jan15, -1).day == 15);
    static_assert(add_months_clamped(jan15, 12).year == 2027);
    static_assert(add_months_clamped(jan15, 12).month == 1);

    // Multi-month steps clamp against the final month, not the intermediate one.
    static_assert(add_months_clamped(jan31, 3).month == 4);
    static_assert(add_months_clamped(jan31, 3).day == 30);

    // Month lengths.
    static_assert(dormhub::logic::days_in_month(2026, 2) == 28);
    static_assert(dormhub::logic::days_in_month(2024, 2) == 29);
    static_assert(dormhub::logic::days_in_month(2000, 2) == 29);  // /400
    static_assert(dormhub::logic::days_in_month(1900, 2) == 28);  // /100
    static_assert(dormhub::logic::days_in_month(2026, 4) == 30);
    static_assert(dormhub::logic::days_in_month(2026, 12) == 31);

    // Consolidated range checks. These bounds were previously written out at
    // each call site (stored-image validation, mutator guards, importer), which
    // is how an out-of-range alarm once reached flash. Each helper is now the
    // single definition, so its edges are pinned here.
    using dormhub::AlarmItem;
    using dormhub::Course;
    using dormhub::CourseException;
    using dormhub::TaskItem;

    AlarmItem alarm{};
    alarm.minute_of_day = dormhub::alarm_limits::kMaxMinuteOfDay;
    alarm.snooze_minutes = dormhub::alarm_limits::kMaxSnoozeMinutes;
    alarm.weekday_mask = dormhub::alarm_limits::kMaxWeekdayMask;
    alarm.type = dormhub::AlarmType::kExam;
    assert(dormhub::alarm_in_range(alarm));
    alarm.minute_of_day = dormhub::alarm_limits::kMaxMinuteOfDay + 1;
    assert(!dormhub::alarm_in_range(alarm));
    alarm.minute_of_day = 0;
    alarm.snooze_minutes = dormhub::alarm_limits::kMaxSnoozeMinutes + 1;
    assert(!dormhub::alarm_in_range(alarm));
    alarm.snooze_minutes = 0;
    alarm.weekday_mask = dormhub::alarm_limits::kMaxWeekdayMask + 1;
    assert(!dormhub::alarm_in_range(alarm));

    Course course{};
    course.weekday = dormhub::kMaxWeekday;
    course.start_minute = 0;
    course.end_minute = dormhub::kMinutesPerDay;
    course.parity = dormhub::WeekParity::kEven;
    assert(dormhub::course_in_range(course));
    course.end_minute = course.start_minute;  // zero-length lesson
    assert(!dormhub::course_in_range(course));
    course.end_minute = dormhub::kMinutesPerDay + 1;
    assert(!dormhub::course_in_range(course));
    course.end_minute = 60;
    course.weekday = dormhub::kMaxWeekday + 1;
    assert(!dormhub::course_in_range(course));

    // A cancellation legitimately carries no times; other kinds must.
    CourseException exception{};
    exception.type = dormhub::CourseExceptionType::kCancelled;
    assert(dormhub::course_exception_in_range(exception));
    exception.type = dormhub::CourseExceptionType::kReschedule;
    assert(!dormhub::course_exception_in_range(exception));
    exception.start_minute = 600;
    exception.end_minute = 660;
    assert(dormhub::course_exception_in_range(exception));

    TaskItem task{};
    task.priority = 3;
    task.type = dormhub::TaskType::kEvent;
    task.status = dormhub::TaskStatus::kCancelled;
    task.repeat = dormhub::RepeatRule::kMonthly;
    assert(dormhub::task_in_range(task));
    task.priority = 4;
    assert(!dormhub::task_in_range(task));

    assert(dormhub::focus_duration_in_range(1, 1));
    assert(dormhub::focus_duration_in_range(dormhub::kMaxFocusWorkMinutes,
                                            dormhub::kMaxFocusBreakMinutes));
    assert(!dormhub::focus_duration_in_range(0, 5));
    assert(!dormhub::focus_duration_in_range(5, 0));
    assert(!dormhub::focus_duration_in_range(dormhub::kMaxFocusWorkMinutes + 1, 5));
    assert(!dormhub::focus_duration_in_range(5, dormhub::kMaxFocusBreakMinutes + 1));

    return 0;
}
