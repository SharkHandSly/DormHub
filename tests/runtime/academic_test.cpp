#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <memory>

#include "dormhub/academic.hpp"
#include "dormhub/ui.hpp"

namespace {
time_t date(int day, int hour = 0, int minute = 0) {
    std::tm local{};
    local.tm_year = 126;
    local.tm_mon = 9;
    local.tm_mday = day;
    local.tm_hour = hour;
    local.tm_min = minute;
    return mktime(&local);
}

dormhub::Course course(const char* name, uint8_t id, uint8_t weekday,
                        uint16_t start, uint16_t end,
                        dormhub::WeekParity parity = dormhub::WeekParity::kEvery,
                        uint32_t weeks = 3) {
    dormhub::Course value{};
    std::snprintf(value.name, sizeof(value.name), "%s", name);
    value.id = id;
    value.weekday = weekday;
    value.start_minute = start;
    value.end_minute = end;
    value.parity = parity;
    value.week_mask = weeks;
    value.enabled = 1;
    value.remind_minutes = 10;
    return value;
}
}

int main() {
    using namespace dormhub;
    static_assert(ui::timetable_slot(440, 480) == 1);
    static_assert(ui::timetable_slot(880, 925) == 9);
    static_assert(ui::timetable_slot(610, 635) == -1);
    setenv("TZ", "CST-8", 1);
    tzset();
    auto& model = Model::instance();
    assert(model.initialize() == ESP_OK);
    auto state = std::make_unique<PersistentState>(model.state());
    state->semester = {date(5), date(19), 2};
    state->course_count = 6;
    state->course_exception_count = state->calendar_rule_count = 0;
    state->courses[0] = course("Monday", 1, 1, 480, 540);
    state->courses[1] = course("Odd", 2, 2, 600, 645, WeekParity::kOdd);
    state->courses[2] = course("Even", 3, 2, 600, 645, WeekParity::kEven);
    state->courses[3] = course("Custom", 4, 1, 610, 635);
    state->courses[4] = course("Disabled", 5, 3, 480, 540);
    state->courses[4].enabled = 0;
    state->courses[5] = course("Week2", 6, 1, 700, 730, WeekParity::kEvery, 2);
    academic::CourseOccurrence output[academic::kMaxDayCourses]{};
    assert(academic::day_courses(*state, date(5, 23), output, academic::kMaxDayCourses) == 2);
    assert(output[0].course.id == 1 && output[1].course.id == 4);
    assert(output[0].start_epoch == date(5, 8));
    assert(academic::day_courses(*state, date(12), output, academic::kMaxDayCourses) == 3);
    assert(output[2].course.id == 6);
    assert(academic::day_courses(*state, date(6), output, academic::kMaxDayCourses) == 1);
    assert(output[0].course.id == 2);
    assert(academic::day_courses(*state, date(13), output, academic::kMaxDayCourses) == 1);
    assert(output[0].course.id == 3);
    assert(academic::day_courses(*state, date(19), output, academic::kMaxDayCourses) == 0);
    assert(academic::day_courses(*state, date(7), output, academic::kMaxDayCourses) == 0);

    // A swap uses the source date's week/parity in both directions, while the
    // occurrence timestamps remain on the actual destination date.
    state->calendar_rule_count = 1;
    state->calendar_rules[0] = {date(6), date(6), date(13), 1, CalendarRuleType::kSwap};
    assert(academic::day_courses(*state, date(6), output, academic::kMaxDayCourses) == 1);
    assert(output[0].course.id == 3 && output[0].temporary_change);
    assert(output[0].start_epoch == date(6, 10));
    assert(academic::day_courses(*state, date(13), output, academic::kMaxDayCourses) == 1);
    assert(output[0].course.id == 2 && output[0].start_epoch == date(13, 10));

    // Per-course exceptions are attached to the actual date after the swap.
    state->course_exception_count = 1;
    state->course_exceptions[0] = {};
    auto& change = state->course_exceptions[0];
    change.course_id = 3;
    change.date_epoch = date(6);
    change.type = CourseExceptionType::kReschedule;
    change.enabled = 1;
    change.start_minute = 660;
    change.end_minute = 705;
    std::snprintf(change.room, sizeof(change.room), "Room B");
    assert(academic::day_courses(*state, date(6), output, academic::kMaxDayCourses) == 1);
    assert(output[0].start_epoch == date(6, 11));
    assert(std::strcmp(output[0].course.room, "Room B") == 0);
    change.type = CourseExceptionType::kCancelled;
    assert(academic::day_courses(*state, date(6), output, academic::kMaxDayCourses) == 0);

    change.type = CourseExceptionType::kMakeup;
    change.course_id = 0;
    std::snprintf(change.course_name, sizeof(change.course_name), "Makeup");
    assert(academic::day_courses(*state, date(6), output, academic::kMaxDayCourses) == 2);
    state->calendar_rule_count = 2;
    state->calendar_rules[1] = {date(5), date(6), 0, 2, CalendarRuleType::kHoliday};
    assert(academic::day_courses(*state, date(5), output, academic::kMaxDayCourses) == 0);
    assert(academic::day_courses(*state, date(6), output, academic::kMaxDayCourses) == 0);
    assert(academic::day_courses(*state, date(13), output, academic::kMaxDayCourses) == 1);

    // Custom times survive; a small buffer always retains the earliest items.
    state->calendar_rule_count = state->course_exception_count = 0;
    state->courses[0] = course("Late", 1, 1, 900, 940);
    assert(academic::day_courses(*state, date(5), output, 1) == 1);
    assert(output[0].course.id == 4 && output[0].course.start_minute == 610);
    assert(academic::day_courses(*state, date(5), nullptr, 0) == 0);
    state->courses[0] = course("Monday", 1, 1, 480, 540);
    assert(model.replace(*state) == ESP_OK);
    for (const int minute : {0, 30, 59}) {
        const time_t now = date(5, 8, minute);
        std::tm local{};
        localtime_r(&now, &local);
        const auto current = academic::current_course(now, local);
        assert(current.valid && current.course.id == 1 && current.end_epoch == date(5, 9));
        if (minute > 0) assert(academic::next_course(now, local).course.id == 4);
    }
    const time_t end = date(5, 9);
    std::tm local{};
    localtime_r(&end, &local);
    assert(!academic::current_course(end, local).valid);
    assert(academic::tomorrow_first_course(end, local).course.id == 2);
    const auto next = academic::next_course(date(5, 10), local);
    assert(next.course.id == 4 && next.minutes_until == 10);
    assert(academic::course_reminder_due(next));

    // A different-weekday swap removes the old day and exposes imported times.
    state->calendar_rule_count = 1;
    state->calendar_rules[0] = {date(5), date(5), date(6), 1, CalendarRuleType::kSwap};
    assert(academic::day_courses(*state, date(5), output, academic::kMaxDayCourses) == 1);
    assert(output[0].course.id == 2 && output[0].course.weekday == 1);
    assert(academic::day_courses(*state, date(6), output, academic::kMaxDayCourses) == 2);
    assert(output[1].course.id == 4 && output[1].course.weekday == 2);
    state->calendar_rule_count = 0;
    state->course_exception_count = 1;
    change = {};
    change.date_epoch = date(11);
    change.type = CourseExceptionType::kMakeup;
    change.enabled = 1;
    change.start_minute = 610;
    change.end_minute = 635;
    std::snprintf(change.course_name, sizeof(change.course_name), "Sunday custom");
    assert(academic::day_courses(*state, date(11), output, academic::kMaxDayCourses) == 1);
    assert(output[0].course.weekday == 0 && output[0].start_epoch == date(11, 10, 10));
    std::puts("Academic date/parity/swap/holiday/current-course tests passed");
}
