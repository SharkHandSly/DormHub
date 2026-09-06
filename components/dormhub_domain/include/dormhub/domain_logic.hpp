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

}  // namespace dormhub::logic
