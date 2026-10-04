#pragma once

#include <cstdint>

namespace dormhub::logic {

constexpr int semester_week(int64_t now, int64_t start, int64_t end,
                            uint8_t total_weeks) {
    constexpr int64_t kWeekSeconds = 7LL * 24LL * 60LL * 60LL;
    if (now < start || now >= end || total_weeks == 0) return 0;
    const int week = static_cast<int>((now - start) / kWeekSeconds) + 1;
    return week <= total_weeks ? week : 0;
}

constexpr int days_until_next_monday(int weekday) {
    return weekday == 0 ? 1 : 8 - weekday;
}

constexpr bool task_reminder_due(int64_t now, int64_t reminder_epoch,
                                 bool open, bool completed, bool fired) {
    return open && !completed && !fired && reminder_epoch > 0 && now >= reminder_epoch;
}

// Called by advance_repeat for RepeatRule::kMonthly, kept here because the
// calendar arithmetic is the part that is easy to get wrong and worth testing
// directly.
//
// Two-step now, and both steps matter:
//   1. clamp the day to the target month's length,
//   2. then shift the month, so mktime() never sees a day that does not exist.
//
// Doing only the shift, as this used to, lets mktime() normalise 2月31日 into
// 3月3日: a task due on the 31st drifts forward every time it repeats, by an
// amount that varies with the month.
struct CivilDate {
    int year;
    int month;  // 1-12
    int day;    // 1-31
};

constexpr bool leap_year(int year) {
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

constexpr int days_in_month(int year, int month) {
    if (month == 2) return leap_year(year) ? 29 : 28;
    if (month == 4 || month == 6 || month == 9 || month == 11) return 30;
    return 31;
}

constexpr CivilDate add_months_clamped(CivilDate date, int months) {
    int month_index = date.year * 12 + (date.month - 1) + months;
    CivilDate result{};
    // Floor division, so a negative month index still yields a valid year.
    result.year = month_index >= 0 ? month_index / 12 : (month_index - 11) / 12;
    result.month = month_index - result.year * 12 + 1;
    const int last_day = days_in_month(result.year, result.month);
    result.day = date.day > last_day ? last_day : date.day;
    return result;
}

}  // namespace dormhub::logic
