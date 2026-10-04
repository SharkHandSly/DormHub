#include <cassert>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <memory>
#include <unistd.h>
#include "dormhub/model.hpp"
#include "dormhub/quote_queue.hpp"
#include "esp_crc.h"
#include "nvs.h"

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

    for (const char* recovery : {"/flash/config/state-v4.bin.tmp", "/flash/config/state-v4.bin.bak"}) {
        assert(model.save() == ESP_OK);
        assert(std::rename("/flash/config/state-v4.bin", recovery) == 0);
        assert(model.initialize() == ESP_OK);
        assert(model.state().focus.status == FocusStatus::kPaused);
        assert(model.state().focus.paused_phase == FocusStatus::kBreak);
        assert(model.toggle_focus() == ESP_OK);
    }
    // The NVS state_v3 key holds a schema 3 image, so it takes the same
    // migration route and still keeps the paused focus session.
    auto nvs_image = std::unique_ptr<PersistentState>(
        new (std::nothrow) PersistentState(model.state()));
    assert(nvs_image);
    nvs_image->schema_version = 3;
    nvs_image->crc32 = esp_crc32_le(0, reinterpret_cast<const uint8_t*>(nvs_image.get()),
                                    offsetof(PersistentState, crc32));
    const auto* bytes = reinterpret_cast<const unsigned char*>(nvs_image.get());
    test_nvs_blob.assign(bytes, bytes + sizeof(*nvs_image));
    assert(unlink("/flash/config/state-v4.bin") == 0);
    assert(model.initialize() == ESP_OK);
    assert(model.state().focus.status == FocusStatus::kPaused);
    assert(model.state().focus.paused_phase == FocusStatus::kBreak);
    assert(model.stop_focus() == ESP_OK);
    assert(model.initialize() == ESP_OK);
    assert(model.state().focus.status == FocusStatus::kIdle);

    // A schema 3 image carries the same record layout, so the firmware has to
    // read it and swap in the new timetable. Installing defaults instead would
    // silently drop the tasks, alarms, focus statistics and settings that the
    // device already held.
    {
        assert(model.configure_focus(30, 6, "migration-probe") == ESP_OK);
        assert(model.save() == ESP_OK);
        const uint8_t expected_tasks = model.state().task_count;
        const uint8_t expected_alarms = model.state().alarm_count;

        auto previous = std::unique_ptr<PersistentState>(
            new (std::nothrow) PersistentState(model.state()));
        assert(previous);
        previous->schema_version = 3;
        std::snprintf(previous->courses[0].name, sizeof(previous->courses[0].name), "STALE");
        // The old seed stored the class name in the room field; loading must
        // clear it so the UI stops rendering "教室 高一12班".
        std::snprintf(previous->courses[0].room, sizeof(previous->courses[0].room), "高一12班");
        previous->crc32 = esp_crc32_le(0, reinterpret_cast<const uint8_t*>(previous.get()),
                                       offsetof(PersistentState, crc32));
        FILE* file = std::fopen("/flash/config/state-v3.bin", "wb");
        assert(file != nullptr);
        assert(std::fwrite(previous.get(), 1, sizeof(*previous), file) == sizeof(*previous));
        assert(std::fclose(file) == 0);
        assert(unlink("/flash/config/state-v4.bin") == 0);

        assert(model.initialize() == ESP_OK);
        // User data survives...
        assert(std::strcmp(model.state().focus.subject, "migration-probe") == 0);
        assert(model.state().focus.work_minutes == 30);
        assert(model.state().task_count == expected_tasks);
        assert(model.state().alarm_count == expected_alarms);
        // ...and the timetable is replaced rather than kept.
        assert(model.state().course_count == 76);
        for (uint8_t i = 0; i < model.state().course_count; ++i) {
            assert(std::strcmp(model.state().courses[i].name, "STALE") != 0);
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
    std::puts("Focus restart/recovery and 30-quote queue tests passed");
}
