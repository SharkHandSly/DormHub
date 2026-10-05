#include <cassert>
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <memory>
#include <unistd.h>
#include "dormhub/model.hpp"
#include "dormhub/quote_queue.hpp"
#include "esp_crc.h"
#include "nvs.h"

namespace {
using namespace dormhub;
struct LegacyFocusV4 {
    char subject[48]; uint16_t work_minutes, break_minutes;
    uint32_t remaining_seconds, today_focus_seconds;
    uint16_t completed_cycles; FocusStatus status, paused_phase;
    FocusDay history[kFocusHistoryDays];
};
struct LegacyStateV4 {
    uint32_t magic; uint16_t schema_version, size;
    SemesterSettings semester;
    uint8_t course_count, course_exception_count, task_count, alarm_count, dorm_item_count;
    uint8_t reserved[3];
    Course courses[kMaxCourses]; CourseException course_exceptions[kMaxCourseExceptions];
    TaskItem tasks[kMaxTasks]; AlarmItem alarms[kMaxAlarms]; LegacyFocusV4 focus;
    DormItem dorm_items[kMaxDormItems]; DeviceSettings settings; ReaderState reader;
    uint32_t crc32;
};
static_assert(sizeof(LegacyStateV4) == 25656, "Fixture must match old firmware");
std::unique_ptr<LegacyStateV4> legacy_fixture(const PersistentState& current, uint16_t schema) {
    auto old = std::make_unique<LegacyStateV4>();
    std::memcpy(old.get(), &current, offsetof(LegacyStateV4, focus));
    std::memcpy(&old->focus, &current.focus, sizeof(old->focus));
    std::copy_n(current.dorm_items, kMaxDormItems, old->dorm_items);
    old->settings = current.settings; old->reader = current.reader;
    old->schema_version = schema; old->size = sizeof(*old);
    for (auto& task : old->tasks) task.id = 0;
    for (auto& alarm : old->alarms) alarm.id = 0;
    return old;
}
void legacy_crc(LegacyStateV4& old) {
    old.crc32 = esp_crc32_le(0, reinterpret_cast<const uint8_t*>(&old), offsetof(LegacyStateV4, crc32));
}
}

int main() {
    using namespace dormhub;
    auto& model = Model::instance();
    assert(model.initialize() == ESP_OK);
    assert(model.state().focus.status == FocusStatus::kIdle);
    assert(model.configure_focus(25, 5, "test") == ESP_OK);
    assert(model.toggle_focus() == ESP_OK);
    model.tick_focus(123, 2026257);
    assert(model.save() == ESP_OK);
    const auto checkpoint = model.state().focus;
    assert(model.initialize() == ESP_OK);
    assert(model.state().focus.status == FocusStatus::kPaused);
    assert(model.state().focus.paused_phase == FocusStatus::kRunning);
    model.tick_focus(3600, 2026257);
    assert(model.state().focus.remaining_seconds == checkpoint.remaining_seconds);
    assert(model.state().focus.today_focus_seconds == checkpoint.today_focus_seconds);
    assert(std::strcmp(model.state().focus.subject, "test") == 0);
    assert(model.initialize() == ESP_OK);  // a second reboot stays paused
    assert(model.toggle_focus() == ESP_OK);
    model.tick_focus(checkpoint.remaining_seconds, 2026257);
    assert(model.state().focus.status == FocusStatus::kBreak);
    model.tick_focus(10, 2026257);
    assert(model.save() == ESP_OK);
    assert(model.initialize() == ESP_OK);
    assert(model.state().focus.status == FocusStatus::kPaused);
    assert(model.state().focus.paused_phase == FocusStatus::kBreak);
    assert(model.state().focus.remaining_seconds == 290);
    assert(model.state().focus.completed_cycles == 1);
    assert(model.toggle_focus() == ESP_OK);
    assert(model.state().focus.status == FocusStatus::kBreak);

    for (const char* recovery : {"/flash/config/state-v5.bin.tmp", "/flash/config/state-v5.bin.bak"}) {
        assert(model.save() == ESP_OK);
        assert(std::rename("/flash/config/state-v5.bin", recovery) == 0);
        assert(model.initialize() == ESP_OK);
        assert(model.state().focus.status == FocusStatus::kPaused);
        assert(model.state().focus.paused_phase == FocusStatus::kBreak);
        assert(model.toggle_focus() == ESP_OK);
    }
    // The NVS state_v3 key holds a schema 3 image, so it takes the same
    // migration route and still keeps the paused focus session.
    auto nvs_image = legacy_fixture(model.state(), 3);
    assert(nvs_image);
    legacy_crc(*nvs_image);
    const auto* bytes = reinterpret_cast<const unsigned char*>(nvs_image.get());
    test_nvs_blob.assign(bytes, bytes + sizeof(*nvs_image));
    assert(unlink("/flash/config/state-v5.bin") == 0);
    assert(model.initialize() == ESP_OK);
    assert(model.state().focus.status == FocusStatus::kPaused);
    assert(model.state().focus.paused_phase == FocusStatus::kBreak);
    assert(model.stop_focus() == ESP_OK);
    assert(model.initialize() == ESP_OK);
    assert(model.state().focus.status == FocusStatus::kIdle);

    // Genuine old layouts migrate without replacing user-edited courses.
    {
        assert(model.configure_focus(30, 6, "migration-probe") == ESP_OK);
        assert(model.save() == ESP_OK);
        const uint8_t expected_tasks = model.state().task_count;
        const uint8_t expected_alarms = model.state().alarm_count;

        auto previous = legacy_fixture(model.state(), 3);
        assert(previous);
        std::snprintf(previous->courses[0].name, sizeof(previous->courses[0].name), "STALE");
        // The old seed stored the class name in the room field; loading must
        // clear it so the UI stops rendering "教室 高一12班".
        std::snprintf(previous->courses[0].room, sizeof(previous->courses[0].room), "高一12班");
        legacy_crc(*previous);
        FILE* file = std::fopen("/flash/config/state-v3.bin", "wb");
        assert(file != nullptr);
        assert(std::fwrite(previous.get(), 1, sizeof(*previous), file) == sizeof(*previous));
        assert(std::fclose(file) == 0);
        assert(unlink("/flash/config/state-v5.bin") == 0);

        assert(model.initialize() == ESP_OK);
        // User data survives...
        assert(std::strcmp(model.state().focus.subject, "migration-probe") == 0);
        assert(model.state().focus.work_minutes == 30);
        assert(model.state().task_count == expected_tasks);
        assert(model.state().alarm_count == expected_alarms);
        // ...and custom courses stay intact.
        assert(model.state().course_count == 76);
        assert(std::strcmp(model.state().courses[0].name, "STALE") == 0);
        for (uint8_t i = 0; i < model.state().course_count; ++i) {
            assert(model.state().courses[i].room[0] == '\0');
        }
        // The migration consumes the schema 3 image so it cannot be replayed.
        assert(unlink("/flash/config/state-v3.bin") != 0);
    }

    // An out-of-range record must never reach flash. The web alarm form passes
    // snooze and weekday values straight through, and a bad record used to be
    // written successfully; the next boot then rejected the whole state file
    // and fell back to defaults, losing every task, alarm and focus statistic.
    {
        const uint8_t tasks_before = model.state().task_count;
        const uint8_t alarms_before = model.state().alarm_count;
        const auto focus_before = model.state().focus;

        AlarmItem alarm{};
        std::snprintf(alarm.title, sizeof(alarm.title), "bad snooze");
        alarm.minute_of_day = 600;
        alarm.snooze_minutes = 61;  // validate() allows at most 60
        alarm.enabled = 1;
        assert(model.add_alarm(alarm) == ESP_ERR_INVALID_ARG);
        assert(model.state().alarm_count == alarms_before);

        alarm.snooze_minutes = 5;
        alarm.weekday_mask = 0x80;  // validate() allows at most 0x7f
        assert(model.add_alarm(alarm) == ESP_ERR_INVALID_ARG);
        assert(model.state().alarm_count == alarms_before);

        alarm.weekday_mask = 0x1f;
        alarm.minute_of_day = 1440;  // validate() requires < 1440
        assert(model.add_alarm(alarm) == ESP_ERR_INVALID_ARG);
        assert(model.state().alarm_count == alarms_before);

        // A valid record still lands normally.
        alarm.minute_of_day = 600;
        assert(model.add_alarm(alarm) == ESP_OK);
        assert(model.state().alarm_count == alarms_before + 1);
        assert(model.remove_alarm(model.state().alarm_count - 1) == ESP_OK);

        // The device still boots from the surviving image with its data intact.
        assert(model.initialize() == ESP_OK);
        assert(model.state().task_count == tasks_before);
        assert(model.state().alarm_count == alarms_before);
        assert(model.state().focus.work_minutes == focus_before.work_minutes);
        assert(std::strcmp(model.state().focus.subject, focus_before.subject) == 0);
        // Alarm updates and deletion of an earlier slot cannot retarget an ID.
        alarm.minute_of_day = 610; std::strcpy(alarm.title, "first");
        assert(model.add_alarm(alarm) == ESP_OK);
        const size_t first_index = model.state().alarm_count - 1;
        const uint8_t first_id = model.state().alarms[first_index].id;
        std::strcpy(alarm.title, "second");
        assert(model.add_alarm(alarm) == ESP_OK);
        const uint8_t second_id = model.state().alarms[first_index + 1].id;
        assert(first_id && second_id && first_id != second_id);
        alarm.id = first_id; alarm.minute_of_day = 620;
        assert(model.update_alarm(first_index + 1, alarm) == ESP_OK);
        assert(model.state().alarms[first_index + 1].id == second_id);
        assert(model.remove_alarm(first_index) == ESP_OK);
        assert(model.alarm_index_by_id(second_id) == static_cast<int>(first_index));
        assert(model.initialize() == ESP_OK);
        assert(model.alarm_index_by_id(second_id) == static_cast<int>(first_index));
        assert(model.remove_alarm(first_index) == ESP_OK);
    }

    // IDs survive array compaction and reboot. Completion undo must restore
    // the original occurrence, including monthly dates clamped at month-end.
    {
        const uint8_t kept_id = model.state().tasks[1].id;
        const uint8_t deleted_id = model.state().tasks[0].id;
        assert(model.remove_task(0) == ESP_OK);
        assert(model.task_index_by_id(kept_id) == 0);
        TaskItem task{};
        std::strcpy(task.title, "Math assignment"); std::strcpy(task.course, "Mathematics");
        std::tm local{}; local.tm_year = 126; local.tm_mon = 0; local.tm_mday = 31; local.tm_hour = 18;
        task.due_epoch = mktime(&local); task.reminder_epoch = task.due_epoch - 86400;
        task.repeat = RepeatRule::kMonthly;
        assert(model.add_task(task) == ESP_OK);
        const uint8_t id = model.state().tasks[model.state().task_count - 1].id;
        assert(id != 0 && id != deleted_id && id != kept_id);
        const int index = model.task_index_by_id(id);
        uint8_t reminded_index = 0;
        assert(model.check_task_reminder(task.reminder_epoch, reminded_index));
        assert(reminded_index == index && model.state().tasks[index].reminder_fired == 1);
        assert(model.set_task_completed(id, true) == ESP_OK);
        time_t due = model.state().tasks[index].due_epoch;
        localtime_r(&due, &local);
        assert(local.tm_mon == 1 && local.tm_mday == 28);
        assert(model.state().tasks[index].reminder_epoch == due - 86400);
        assert(model.state().tasks[index].status == TaskStatus::kOpen);
        assert(model.state().task_completions[index].valid);
        assert(model.initialize() == ESP_OK);
        assert(model.task_index_by_id(kept_id) == 0);
        assert(model.set_task_completed(id, false) == ESP_OK);
        assert(model.state().tasks[index].due_epoch == task.due_epoch);
        assert(model.state().tasks[index].reminder_epoch == task.reminder_epoch);
        assert(model.state().tasks[index].reminder_fired == 1);
        assert(!model.state().task_completions[index].valid);
        // Changing only its display text keeps reminder state and its ID.
        TaskItem edited = model.state().tasks[index];
        std::strcpy(edited.title, "Renamed assignment"); edited.id = 99;
        assert(model.update_task(index, edited) == ESP_OK);
        assert(model.state().tasks[index].id == id);

        // Abandoned partial time is counted once; running configuration cannot
        // silently reset an existing session.
        assert(model.start_task_focus(id, 1, 1) == ESP_OK);
        assert(std::strcmp(model.state().focus.subject, "Mathematics") == 0);
        assert(model.configure_focus(25, 5, "other") == ESP_ERR_INVALID_STATE);
        assert(model.start_focus(25, 5, "other") == ESP_ERR_INVALID_STATE);
        model.tick_focus(20, 2026277);
        // A management edit that replaces a live snapshot keeps running focus,
        // reminder latches and the active alarm available for snooze.
        AlarmItem active{};
        std::strcpy(active.title, "runtime guard"); active.one_shot_epoch = 100;
        active.snooze_minutes = 5; active.enabled = 1;
        assert(model.add_alarm(active) == ESP_OK);
        std::tm alarm_local{};
        assert(model.check_alarm(100, alarm_local));
        auto live_edit = std::make_unique<PersistentState>(model.state());
        std::strcpy(live_edit->courses[0].room, "Edited room");
        assert(model.replace(*live_edit, true) == ESP_OK);
        assert(model.state().focus.status == FocusStatus::kRunning);
        assert(model.state().focus.remaining_seconds == 40);
        assert(model.state().tasks[index].reminder_fired == 1);
        assert(model.snooze_active_alarm(100) == ESP_OK);
        assert(model.remove_alarm(model.state().alarm_count - 1) == ESP_OK);
        assert(model.stop_focus() == ESP_OK);
        assert(model.state().subject_focus_count > 0);
        auto seconds_for = [&model](const char* subject) {
            uint32_t seconds = 0;
            for (uint8_t i = 0; i < model.state().subject_focus_count; ++i)
                if (std::strcmp(model.state().subject_focus[i].subject, subject) == 0)
                    for (const auto& day : model.state().subject_focus[i].history) seconds += day.focus_seconds;
            return seconds;
        };
        assert(seconds_for("Mathematics") == 20);
        assert(model.initialize() == ESP_OK);
        assert(seconds_for("Mathematics") == 20);
        assert(model.start_task_focus(id, 1, 1) == ESP_OK);
        assert(model.tick_focus(80, 2026277));
        assert(model.state().focus.status == FocusStatus::kPaused);
        assert(model.state().focus.paused_phase == FocusStatus::kBreak);
        assert(model.state().focus.remaining_seconds == 60); // surplus cannot consume confirmation
        assert(model.state().focus.pending_task_id == id);
        assert(model.state().tasks[index].due_epoch == task.due_epoch);
        assert(seconds_for("Mathematics") == 80);
        assert(model.initialize() == ESP_OK);
        assert(model.state().focus.pending_task_id == id);
        assert(model.confirm_focus_task(false) == ESP_OK);
        assert(model.state().focus.status == FocusStatus::kBreak);
        assert(model.state().tasks[index].due_epoch == task.due_epoch);
        assert(model.stop_focus() == ESP_OK);
        assert(model.start_task_focus(id, 1, 1) == ESP_OK);
        assert(model.tick_focus(60, 2026278));
        assert(model.confirm_focus_task(true) == ESP_OK);
        assert(model.state().tasks[index].due_epoch > task.due_epoch);
        assert(model.state().focus.task_id == 0);
        assert(model.stop_focus() == ESP_OK);
        assert(model.set_task_completed(id, false) == ESP_OK);
        assert(model.start_task_focus(id, 1, 1) == ESP_OK);
        assert(model.tick_focus(60, 2026278));
        // Completing the task elsewhere before responding cannot accidentally
        // complete its next occurrence on the stale focus confirmation.
        assert(model.set_task_completed(id, true) == ESP_OK);
        const int64_t next_due = model.state().tasks[index].due_epoch;
        assert(model.confirm_focus_task(true) == ESP_OK);
        assert(model.state().tasks[index].due_epoch == next_due);
        assert(model.stop_focus() == ESP_OK);
        assert(model.start_task_focus(id, 1, 1) == ESP_OK);
        model.tick_focus(60, 2026278);
        assert(model.remove_task(index) == ESP_OK);
        assert(model.state().focus.task_id == 0 && model.state().focus.pending_task_id == 0);
        assert(model.confirm_focus_task(true) == ESP_ERR_INVALID_STATE);
        assert(model.stop_focus() == ESP_OK);
        assert(model.start_focus(1, 1, "Physics") == ESP_OK);
        model.tick_focus(10, 2026286);
        assert(seconds_for("Mathematics") == 0); // calendar days, not seven active days
        assert(seconds_for("Physics") == 10);
        assert(model.stop_focus() == ESP_OK);
    }
    {
        // A Friday due date advances to Monday, while its reminder retains the
        // original one-day lead instead of independently skipping the weekend.
        TaskItem task{};
        std::strcpy(task.title, "Weekday reminder");
        std::tm local{}; local.tm_year = 126; local.tm_mon = 9; local.tm_mday = 2; local.tm_hour = 18;
        task.due_epoch = mktime(&local); task.reminder_epoch = task.due_epoch - 86400;
        task.repeat = RepeatRule::kWeekdays;
        assert(model.add_task(task) == ESP_OK);
        const size_t index = model.state().task_count - 1;
        const uint8_t id = model.state().tasks[index].id;
        local.tm_mday = 5;
        const int64_t monday = mktime(&local);
        assert(model.set_task_completed(id, true) == ESP_OK);
        assert(model.state().tasks[index].due_epoch == monday);
        assert(model.state().tasks[index].reminder_epoch == monday - 86400);
        assert(model.set_task_completed(id, false) == ESP_OK);
        assert(model.state().tasks[index].due_epoch == task.due_epoch);
        assert(model.state().tasks[index].reminder_epoch == task.reminder_epoch);
        task = model.state().tasks[index]; task.reminder_epoch = 4102444800LL;
        assert(model.update_task(index, task) == ESP_OK);
        assert(model.set_task_completed(id, true) == ESP_ERR_INVALID_ARG);
        assert(model.state().tasks[index].due_epoch == task.due_epoch);
        assert(model.state().tasks[index].reminder_epoch == task.reminder_epoch);
        assert(!model.state().task_completions[index].valid);
        task.due_epoch = 4102444800LL; task.reminder_epoch = 0; task.repeat = RepeatRule::kDaily;
        assert(model.update_task(index, task) == ESP_OK);
        assert(model.set_task_completed(id, true) == ESP_ERR_INVALID_ARG);
        assert(model.state().tasks[index].due_epoch == task.due_epoch);
        assert(!model.state().task_completions[index].valid);
        assert(model.remove_task(index) == ESP_OK);
    }
    {
        // Deadline edits refer to the same linked assignment both during work
        // and while awaiting confirmation. Completing elsewhere still detaches
        // the session, so an edit of the next occurrence cannot revive it.
        TaskItem task{};
        std::strcpy(task.title, "Deadline edit"); std::strcpy(task.course, "Biology");
        task.due_epoch = 1800000000; task.repeat = RepeatRule::kWeekly;
        assert(model.add_task(task) == ESP_OK);
        const size_t index = model.state().task_count - 1;
        const uint8_t id = model.state().tasks[index].id;
        assert(model.start_task_focus(id, 1, 1) == ESP_OK);
        model.tick_focus(20, 2026286);
        task = model.state().tasks[index]; task.due_epoch += 3600;
        assert(model.update_task(index, task) == ESP_OK);
        assert(model.state().focus.task_due_epoch == task.due_epoch);
        assert(model.state().focus.remaining_seconds == 40);
        assert(model.tick_focus(40, 2026286));
        assert(model.state().focus.pending_task_due_epoch == task.due_epoch);
        task.due_epoch += 3600;
        assert(model.update_task(index, task) == ESP_OK);
        assert(model.state().focus.pending_task_due_epoch == task.due_epoch);
        assert(model.confirm_focus_task(true) == ESP_OK);
        assert(model.state().tasks[index].due_epoch == task.due_epoch + 7 * 86400);
        assert(model.stop_focus() == ESP_OK);
        assert(model.set_task_completed(id, false) == ESP_OK);
        assert(model.start_task_focus(id, 1, 1) == ESP_OK);
        assert(model.tick_focus(60, 2026286));
        const int64_t pending_due = model.state().focus.pending_task_due_epoch;
        assert(model.set_task_completed(id, true) == ESP_OK);
        assert(model.state().focus.task_id == 0);
        task = model.state().tasks[index]; task.due_epoch += 3600;
        assert(model.update_task(index, task) == ESP_OK);
        assert(model.state().focus.pending_task_due_epoch == pending_due);
        assert(model.confirm_focus_task(true) == ESP_OK);
        assert(model.state().tasks[index].due_epoch == task.due_epoch);
        assert(model.stop_focus() == ESP_OK);
        assert(model.remove_task(index) == ESP_OK);
    }
    {
        CalendarRule holiday{1791158400, 1791331200, 0, 0, CalendarRuleType::kHoliday};
        assert(model.add_calendar_rule(holiday) == ESP_OK);
        const uint8_t id = model.state().calendar_rules[0].id;
        assert(id != 0);
        CalendarRule swap{1791417600, 1791417600, 1791504000, 0, CalendarRuleType::kSwap};
        assert(model.add_calendar_rule(swap) == ESP_OK);
        swap.end_date += 86400;
        assert(model.update_calendar_rule(1, swap) == ESP_ERR_INVALID_ARG);
        assert(model.state().calendar_rules[1].start_date == model.state().calendar_rules[1].end_date);
        assert(model.initialize() == ESP_OK);
        assert(model.state().calendar_rule_count == 2 && model.state().calendar_rules[0].id == id);
        holiday.end_date += 86400;
        assert(model.update_calendar_rule(0, holiday) == ESP_OK);
        assert(model.state().calendar_rules[0].id == id);
        assert(model.remove_calendar_rule(0) == ESP_OK);
        assert(model.state().calendar_rule_count == 1);
    }
    // Genuine schema-4 seed correction changes only the complete known triple.
    {
        assert(model.reset_defaults() == ESP_OK);
        auto previous = legacy_fixture(model.state(), 4);
        for (uint8_t i = 0; i < previous->course_count; ++i) {
            Course& c = previous->courses[i];
            if (c.start_minute != 880) continue;
            if (c.weekday == 4 && c.parity == WeekParity::kOdd) c.parity = WeekParity::kEvery;
            else if (c.weekday == 4 && c.parity == WeekParity::kEven) c.weekday = 5;
            else if (c.weekday == 5 && std::strcmp(c.name, "语文") == 0) {
                std::strcpy(c.name, "音乐"); c.parity = WeekParity::kOdd;
            }
        }
        std::strcpy(previous->courses[0].name, "USER CUSTOM");
        std::strcpy(previous->courses[0].room, "User room");
        legacy_crc(*previous);
        FILE* file = std::fopen("/flash/config/state-v4.bin", "wb");
        assert(file && std::fwrite(previous.get(), 1, sizeof(*previous), file) == sizeof(*previous));
        assert(std::fclose(file) == 0 && unlink("/flash/config/state-v5.bin") == 0);
        assert(model.initialize() == ESP_OK);
        assert(std::strcmp(model.state().courses[0].name, "USER CUSTOM") == 0);
        assert(std::strcmp(model.state().courses[0].room, "User room") == 0);
        unsigned music = 0, art = 0, chinese = 0;
        for (uint8_t i = 0; i < model.state().course_count; ++i) {
            const Course& c = model.state().courses[i];
            if (c.start_minute != 880) continue;
            if (c.weekday == 4 && c.parity == WeekParity::kOdd && !std::strcmp(c.name, "音乐")) ++music;
            if (c.weekday == 4 && c.parity == WeekParity::kEven && !std::strcmp(c.name, "美术")) ++art;
            if (c.weekday == 5 && c.parity == WeekParity::kEvery && !std::strcmp(c.name, "语文")) ++chinese;
        }
        assert(music == 1 && art == 1 && chinese == 1);
    }

    daily::QuoteQueue queue{};
    daily::Quote quote{};
    assert(!queue.take(quote));
    for (unsigned i = 0; i < 30; ++i) {
        std::snprintf(quote.text, sizeof(quote.text), "quote-%u", i);
        assert(queue.add(quote, "current"));
        assert(!queue.add(quote, "current"));
    }
    std::strcpy(quote.text, "overflow");
    assert(!queue.add(quote, "current"));
    for (unsigned i = 0; i < 30; ++i) {
        assert(queue.take(quote));
        char expected[32];
        std::snprintf(expected, sizeof(expected), "quote-%u", i);
        assert(std::strcmp(quote.text, expected) == 0);
    }
    assert(!queue.take(quote));
    assert(!queue.add(quote, quote.text));
    assert(queue.add(quote, "different"));
    std::puts("Task IDs, recurrence undo, focus confirmation/statistics, calendar, migration and recovery tests passed");
}
