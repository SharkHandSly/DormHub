#include <cassert>
#include <cstdint>

#include "dormhub/domain_logic.hpp"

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
    return 0;
}
