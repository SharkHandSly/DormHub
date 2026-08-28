#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/time.h>

#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#include "dormhub/board.hpp"
#include "dormhub/event.hpp"
#include "dormhub/event_bus.hpp"
#include "dormhub/model.hpp"
#include "dormhub/platform.hpp"
#include "dormhub/ui.hpp"

namespace {

constexpr char kTag[] = "dormhub";

time_t tm_to_epoch(std::tm value) {
    value.tm_isdst = 0;
    return mktime(&value);
}

bool parse_build_time(std::tm& value) {
    char month_name[4]{};
    int day = 0;
    int year = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
    if (std::sscanf(__DATE__, "%3s %d %d", month_name, &day, &year) != 3 ||
        std::sscanf(__TIME__, "%d:%d:%d", &hour, &minute, &second) != 3) {
        return false;
    }
    constexpr const char* months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                      "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    int month = -1;
    for (int i = 0; i < 12; ++i) {
        if (std::strcmp(month_name, months[i]) == 0) month = i;
    }
    if (month < 0) return false;
    value = {};
    value.tm_year = year - 1900;
    value.tm_mon = month;
    value.tm_mday = day;
    value.tm_hour = hour;
    value.tm_min = minute;
    value.tm_sec = second;
    value.tm_isdst = 0;
    (void)mktime(&value);
    return true;
}

class Application final {
public:
    esp_err_t initialize() {
        setenv("TZ", "CST-8", 1);
        tzset();
        auto& model = dormhub::Model::instance();
        ESP_RETURN_ON_ERROR(model.initialize(), kTag, "model init failed");
        ESP_RETURN_ON_ERROR(dormhub::board::initialize(), kTag, "board init failed");
        ESP_RETURN_ON_ERROR(dormhub::ui::initialize(), kTag, "UI init failed");
        initialize_clock();
        sample_environment();
        sample_battery();
        state_.sd_online = dormhub::board::sd_read_test() == ESP_OK;
        ESP_LOGI(kTag, "hardware env=%ld.%02ldC humidity=%lu.%02lu%% battery=%umV/%u%% sd=%s",
                 static_cast<long>(state_.temperature_centi_c / 100),
                 static_cast<long>(std::abs(state_.temperature_centi_c % 100)),
                 static_cast<unsigned long>(state_.humidity_centi_percent / 100),
                 static_cast<unsigned long>(state_.humidity_centi_percent % 100),
                 state_.battery_mv, state_.battery_percent,
                 state_.sd_online ? "mounted" : "absent");
        refresh_model_view();
        return dormhub::ui::update(state_);
    }

    void run() {
        int64_t last_second = esp_timer_get_time();
        int64_t last_environment = 0;
        int64_t last_battery = 0;
        int64_t last_log = 0;
        while (true) {
            dormhub::Event event{};
            if (dormhub::EventBus::instance().receive(event, pdMS_TO_TICKS(100)) == ESP_OK) {
                handle_event(event);
            }
            const int64_t now_us = esp_timer_get_time();
            if (now_us - last_second >= 1000000) {
                const uint32_t elapsed = static_cast<uint32_t>((now_us - last_second) / 1000000);
                last_second += static_cast<int64_t>(elapsed) * 1000000;
                tick(elapsed);
            }
            if (now_us - last_environment >= 10000000) {
                last_environment = now_us;
                sample_environment();
                dirty_ = true;
            }
            if (now_us - last_battery >= 30000000) {
                last_battery = now_us;
                sample_battery();
                state_.sd_online = dormhub::board::sd_read_test() == ESP_OK;
                dirty_ = true;
            }
            if (now_us - last_log >= 60000000) {
                last_log = now_us;
                ESP_LOGI(kTag, "health heap=%" PRIu32 " min_heap=%" PRIu32
                         " rtc=%s env=%s sd=%s",
                         esp_get_free_heap_size(), esp_get_minimum_free_heap_size(),
                         state_.time_valid ? "ok" : "fail",
                         state_.environment_valid ? "ok" : "fail",
                         state_.sd_online ? "ok" : "absent");
            }
            if (dirty_) {
                refresh_model_view();
                const esp_err_t result = dormhub::ui::update(state_);
                if (result != ESP_OK) ESP_LOGW(kTag, "UI update failed: %s", esp_err_to_name(result));
                dirty_ = false;
            }
        }
    }

private:
    void initialize_clock() {
        std::tm rtc{};
        std::tm build{};
        bool valid = false;
        const bool build_valid = parse_build_time(build);
        if (dormhub::board::read_rtc(rtc, valid) == ESP_OK && valid &&
            rtc.tm_year >= 120 && rtc.tm_mon >= 0 && rtc.tm_mon < 12) {
            const bool stale = build_valid && tm_to_epoch(rtc) + 300 < tm_to_epoch(build);
            if (stale) {
                ESP_LOGW(kTag, "RTC predates this firmware; advancing to build time");
                (void)dormhub::board::set_rtc(build);
                rtc = build;
            }
            sync_system_clock(rtc);
            state_.local_time = rtc;
            state_.time_valid = true;
            ESP_LOGI(kTag, "RTC restored %04d-%02d-%02d %02d:%02d:%02d",
                     rtc.tm_year + 1900, rtc.tm_mon + 1, rtc.tm_mday,
                     rtc.tm_hour, rtc.tm_min, rtc.tm_sec);
            return;
        }
        if (build_valid) {
            sync_system_clock(build);
            const esp_err_t write_result = dormhub::board::set_rtc(build);
            state_.local_time = build;
            state_.time_valid = write_result == ESP_OK;
            ESP_LOGW(kTag, "RTC invalid; initialized from firmware build time (%s)",
                     esp_err_to_name(write_result));
        }
    }

    void sync_system_clock(const std::tm& local) {
        const timeval tv{.tv_sec = tm_to_epoch(local), .tv_usec = 0};
        settimeofday(&tv, nullptr);
    }

    void sample_environment() {
        dormhub::board::EnvironmentReading reading{};
        if (dormhub::board::read_environment(reading) == ESP_OK) {
            state_.temperature_centi_c = reading.temperature_centi_c;
            state_.humidity_centi_percent = reading.humidity_centi_percent;
            state_.environment_valid = reading.valid;
        } else {
            state_.environment_valid = false;
        }
    }

    void sample_battery() {
        dormhub::board::BatteryReading reading{};
        if (dormhub::board::read_battery(reading) == ESP_OK) {
            state_.battery_mv = reading.millivolts;
            state_.battery_percent = reading.percent;
            state_.battery_valid = reading.valid;
        } else {
            state_.battery_valid = false;
        }
    }

    void tick(uint32_t elapsed) {
        time_t now = 0;
        time(&now);
        localtime_r(&now, &state_.local_time);
        std::tm rtc{};
        bool rtc_valid = false;
        if (state_.local_time.tm_sec == 0 &&
            dormhub::board::read_rtc(rtc, rtc_valid) == ESP_OK && rtc_valid) {
            sync_system_clock(rtc);
            state_.local_time = rtc;
            state_.time_valid = true;
            now = tm_to_epoch(rtc);
        }
        auto& model = dormhub::Model::instance();
        if (model.check_alarm(now, state_.local_time)) {
            state_.alarm_ringing = true;
            ESP_LOGI(kTag, "alarm triggered");
            dirty_ = true;
        }
        const bool focus_active = model.state().focus.status == dormhub::FocusStatus::kRunning ||
                                  model.state().focus.status == dormhub::FocusStatus::kBreak;
        if (model.tick_focus(elapsed)) ESP_LOGI(kTag, "focus interval changed");
        const int minute_key = state_.local_time.tm_yday * 1440 +
                               state_.local_time.tm_hour * 60 + state_.local_time.tm_min;
        if (minute_key != last_ui_minute_) {
            last_ui_minute_ = minute_key;
            dirty_ = true;
            if (focus_active) (void)model.save();
        }
        if (focus_active) dirty_ = true;
    }

    void handle_event(const dormhub::Event& event) {
        if (event.type != dormhub::EventType::kInput) return;
        const auto action = static_cast<dormhub::board::InputAction>(event.value_u32);
        auto& model = dormhub::Model::instance();
        if (action == dormhub::board::InputAction::kPrimary) {
            if (state_.alarm_ringing) {
                state_.alarm_ringing = false;
                model.dismiss_alarm();
            } else if (state_.page == dormhub::ui::Page::kTasks) {
                (void)model.toggle_next_task();
            } else if (state_.page == dormhub::ui::Page::kAlarm) {
                time_t now = 0;
                time(&now);
                (void)model.create_or_cancel_quick_alarm(now);
            } else if (state_.page == dormhub::ui::Page::kFocus) {
                (void)model.toggle_focus();
            } else if (state_.page == dormhub::ui::Page::kTimetable &&
                       model.state().course_count > 0) {
                selected_course_ = static_cast<uint8_t>(
                    (selected_course_ + 1U) % model.state().course_count);
            }
        } else if (action == dormhub::board::InputAction::kNext) {
            const auto next = (static_cast<unsigned>(state_.page) + 1U) %
                              static_cast<unsigned>(dormhub::ui::Page::kCount);
            state_.page = static_cast<dormhub::ui::Page>(next);
        } else if (action == dormhub::board::InputAction::kMenu) {
            if (state_.page == dormhub::ui::Page::kFocus) (void)model.stop_focus();
            state_.page = dormhub::ui::Page::kHome;
        }
        dirty_ = true;
    }

    void refresh_model_view() {
        auto& model = dormhub::Model::instance();
        const auto& persistent = model.state();
        const time_t now = tm_to_epoch(state_.local_time);
        state_.semester_week = model.semester_week(now);
        const int course_index = model.next_course_index(state_.local_time, now);
        state_.course_valid = course_index >= 0;
        if (course_index >= 0) {
            const auto& course = persistent.courses[course_index];
            std::snprintf(state_.course_name, sizeof(state_.course_name), "%s", course.name);
            std::snprintf(state_.course_room, sizeof(state_.course_room), "%s", course.room);
            state_.course_start_minute = course.start_minute;
        }
        state_.schedule_count = persistent.course_count;
        if (persistent.course_count > 0) {
            selected_course_ = static_cast<uint8_t>(selected_course_ % persistent.course_count);
            const auto& course = persistent.courses[selected_course_];
            std::snprintf(state_.schedule_name, sizeof(state_.schedule_name), "%s", course.name);
            std::snprintf(state_.schedule_room, sizeof(state_.schedule_room), "%s", course.room);
            state_.schedule_start_minute = course.start_minute;
            state_.schedule_weekday = course.weekday;
            state_.schedule_position = selected_course_;
        }
        state_.open_tasks = 0;
        for (uint8_t i = 0; i < persistent.task_count; ++i) {
            if (persistent.tasks[i].completed == 0) ++state_.open_tasks;
        }
        const int task_index = model.next_task_index();
        if (task_index >= 0) {
            std::snprintf(state_.task_title, sizeof(state_.task_title), "%s",
                          persistent.tasks[task_index].title);
        }
        state_.quick_alarm_enabled = persistent.alarm_count > 0 &&
                                     persistent.alarms[0].enabled != 0;
        state_.quick_alarm_epoch = persistent.alarm_count > 0
                                       ? persistent.alarms[0].one_shot_epoch : 0;
        state_.focus_remaining_seconds = persistent.focus.remaining_seconds;
        state_.focus_today_seconds = persistent.focus.today_focus_seconds;
        state_.focus_cycles = persistent.focus.completed_cycles;
        state_.focus_status = static_cast<uint8_t>(persistent.focus.status);
    }

    dormhub::ui::DashboardState state_{};
    bool dirty_{true};
    int last_ui_minute_{-1};
    uint8_t selected_course_{0};
};

}  // namespace

extern "C" void app_main(void) {
    ESP_LOGI(kTag, "DormHub Phase 1 booting");
    auto& event_bus = dormhub::EventBus::instance();
    ESP_ERROR_CHECK(event_bus.initialize());
    ESP_ERROR_CHECK(dormhub::initialize_platform());
    Application application;
    ESP_ERROR_CHECK(application.initialize());
    ESP_LOGI(kTag, "Phase 1 ready: offline home/schedule/tasks/alarm/focus");
    application.run();
}
