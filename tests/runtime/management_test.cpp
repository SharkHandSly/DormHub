#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <memory>

#include "cJSON.h"
#include "dormhub/management.hpp"
#include "dormhub/model.hpp"
#include "dormhub/storage.hpp"

namespace dormhub::board {
bool sd_mounted() { return false; }
esp_err_t sd_lock(uint32_t) { return ESP_OK; }
void sd_unlock() {}
}
namespace {
esp_err_t manage(const std::string& json) {
    char error[128]{};
    return dormhub::web::apply_management_json(json.c_str(), json.size(), error, sizeof(error));
}
std::string command(const char* collection, const char* op, unsigned id, const char* record = "{}") {
    return std::string("{\"collection\":\"") + collection + "\",\"operation\":\"" + op +
        "\",\"id\":" + std::to_string(id) + ",\"record\":" + record + "}";
}
}
int main() {
    using namespace dormhub;
    setenv("TZ", "CST-8", 1); tzset();
    auto& model = Model::instance();
    assert(model.initialize() == ESP_OK);
    assert(model.start_focus(25, 5, "数学") == ESP_OK);
    model.tick_focus(17, 2026277);
    const auto before = model.state().focus;
    const unsigned course_id = model.state().courses[0].id;
    assert(manage(command("courses", "update", course_id, "{\"teacher\":\"老师\"}")) == ESP_OK);
    assert(model.state().focus.status == FocusStatus::kRunning);
    assert(model.state().focus.remaining_seconds == before.remaining_seconds);
    assert(model.state().focus.today_focus_seconds == before.today_focus_seconds);
    assert(manage(command("settings", "update", 0, "{\"volume\":40}")) == ESP_OK);
    assert(model.state().focus.remaining_seconds == before.remaining_seconds);
    assert(manage(command("focus", "start", 0, "{\"task_id\":0}")) == ESP_ERR_INVALID_STATE);

    // Imported numeric values must be checked before narrowing to uint8_t.
    const auto course_count = model.state().course_count;
    assert(manage(command("courses", "add", 0,
        "{\"name\":\"非法星期\",\"weekday\":256,\"start_minute\":400,\"end_minute\":450}")) == ESP_ERR_INVALID_ARG);
    assert(manage(command("courses", "add", 0,
        "{\"name\":\"小数时间\",\"weekday\":1,\"start_minute\":400.5,\"end_minute\":450}")) == ESP_ERR_INVALID_ARG);
    assert(manage(command("alarms", "add", 0,
        "{\"title\":\"闹钟\",\"weekdays\":127,\"minute\":400,\"snooze\":65537}")) == ESP_ERR_INVALID_ARG);
    assert(model.state().course_count == course_count);
    assert(manage("{\"collection\":\"courses\",\"operation\":\"batch\",\"records\":["
        "{\"name\":\"新课程\",\"weekday\":1,\"start_minute\":400,\"end_minute\":450},"
        "{\"name\":\"坏课程\",\"weekday\":1,\"start_minute\":460,\"end_minute\":450}]}") == ESP_ERR_INVALID_ARG);
    assert(model.state().course_count == course_count);

    assert(manage(command("tasks", "add", 0,
        "{\"title\":\"作业\",\"course\":\"英语\",\"due\":1800000000,\"reminder\":1799999900,\"repeat\":3}")) == ESP_OK);
    const unsigned task_id = model.state().tasks[model.state().task_count - 1].id;
    assert(manage(command("tasks", "complete", task_id)) == ESP_OK);
    const int index = model.task_index_by_id(task_id);
    assert(model.state().tasks[index].due_epoch == 1800000000 + 7 * 86400);
    assert(manage(command("tasks", "complete", task_id, "{\"expected_due\":1800000000}")) == ESP_ERR_INVALID_STATE);
    assert(manage(command("tasks", "reopen", task_id)) == ESP_OK);
    assert(model.state().tasks[index].due_epoch == 1800000000);
    assert(manage(command("tasks", "delete", task_id)) == ESP_OK);
    assert(manage(command("tasks", "complete", task_id)) == ESP_ERR_NOT_FOUND);
    assert(model.state().focus.status == FocusStatus::kRunning);

    // Full backup restores a running timer paused, and carries offline subject
    // statistics and stable record identifiers through the actual JSON codec.
    char* exported = nullptr;
    assert(storage::export_json(&exported) == ESP_OK);
    std::string backup(exported);
    storage::free_json(exported);
    const auto subject_count = model.state().subject_focus_count;
    const unsigned first_task_id = model.state().tasks[0].id;
    assert(storage::import_json(backup.c_str(), backup.size()) == ESP_OK);
    assert(model.state().focus.status == FocusStatus::kPaused);
    assert(model.state().focus.remaining_seconds == before.remaining_seconds);
    assert(model.state().subject_focus_count == subject_count);
    assert(model.state().tasks[0].id == first_task_id);
    assert(model.state().subject_focus[0].history[0].focus_seconds == 17);

    const auto valid_count = model.state().course_count;
    const std::string bad_import = "{\"schema\":3,\"courses\":[{\"name\":\"错误\",\"weekday\":256,\"start_minute\":400,\"end_minute\":450}]}";
    assert(storage::import_json(bad_import.c_str(), bad_import.size()) == ESP_ERR_INVALID_ARG);
    assert(model.state().course_count == valid_count);
    // Preserved reminder latch prevents an unrelated web edit from rearming.
    auto task = model.state().tasks[0]; task.reminder_epoch = 1234;
    assert(model.update_task(0, task) == ESP_OK);
    uint8_t reminded = 255;
    assert(model.check_task_reminder(1234, reminded) && reminded == 0);
    assert(manage(command("courses", "update", course_id, "{\"room\":\"101\"}")) == ESP_OK);
    assert(model.state().tasks[0].reminder_fired == 1);
    const std::string duplicates = "{\"schema\":3,\"tasks\":[{\"id\":1,\"title\":\"一\"},{\"id\":1,\"title\":\"二\"}]}";
    assert(storage::import_json(duplicates.c_str(), duplicates.size()) == ESP_ERR_INVALID_ARG);
    assert(manage("{\"collection\":\"course_exceptions\",\"operation\":\"delete\"}") == ESP_ERR_INVALID_ARG);
    std::puts("Management edits, atomic validation and JSON backup tests passed");
}
