#pragma once

#include <cstdint>
#include <ctime>

#include "esp_err.h"

namespace dormhub::ui {

constexpr uint8_t kTimetableSubjectRows = 16;
constexpr uint8_t kTimetableDays = 7;
struct TimetableSlot { uint16_t start_minute; uint16_t end_minute; };
constexpr TimetableSlot kTimetableSlots[kTimetableSubjectRows]{
    {420, 440}, {440, 480}, {490, 530}, {540, 585},
    {585, 620}, {620, 665}, {675, 720}, {720, 870},
    {870, 880}, {880, 925}, {940, 985}, {995, 1040},
    {1040, 1065}, {1065, 1110}, {1110, 1165}, {1165, 1350},
};
constexpr int timetable_slot(uint16_t start_minute, uint16_t end_minute) {
    for (uint8_t row = 0; row < kTimetableSubjectRows; ++row) {
        if (kTimetableSlots[row].start_minute == start_minute &&
            kTimetableSlots[row].end_minute == end_minute) return row;
    }
    return -1; // Arbitrary imported times remain in the dated detail list.
}

enum class Page : uint8_t {
    kHome,
    kMusic,
    kTimetable,
    kTasks,
    kFocus,
    kEnvironment,
    kTools,
    kDaily,
    kReader,
    kSettings,
    kCount,
};

enum class PlayerControl : uint8_t {
    kPlayPause,
    kPrevious,
    kNext,
    kSeekBack,
    kSeekForward,
    kVolumeDown,
    kVolumeUp,
    kMute,
    kMode,
    kLibrary,
    kStop,
    kOverview,
    kCount,
};

struct DashboardState {
    std::tm local_time;
    bool time_valid;
    int semester_week;
    int32_t temperature_centi_c;
    uint32_t humidity_centi_percent;
    int32_t dewpoint_centi_c;
    char comfort[24];
    int32_t temperature_24h_min;
    int32_t temperature_24h_max;
    int32_t temperature_7d_min;
    int32_t temperature_7d_max;
    bool environment_valid;
    uint16_t battery_mv;
    uint8_t battery_percent;
    bool battery_valid;
    bool sd_online;
    char course_name[48];
    char course_room[24];
    uint16_t course_start_minute;
    uint16_t course_end_minute;
    int32_t course_countdown_minutes;
    bool course_valid;
    bool course_is_current;
    char tomorrow_course_name[48];
    uint16_t tomorrow_course_start_minute;
    uint16_t tomorrow_course_count;
    char schedule_name[48];
    char schedule_room[24];
    uint16_t schedule_start_minute;
    uint16_t schedule_end_minute;
    uint8_t schedule_weekday;
    uint16_t schedule_position;
    uint16_t schedule_count;
    uint16_t schedule_default_position;
    int64_t schedule_date;
    bool schedule_temporary_change;
    char schedule_day_labels[kTimetableDays][20];
    char schedule_subjects[kTimetableSubjectRows][kTimetableDays][16];
    uint16_t schedule_extra_count;
    bool schedule_current_valid;
    uint8_t schedule_current_row;
    uint8_t schedule_current_day;
    bool schedule_overview_mode;
    char task_title[64];
    char task_type[16];
    int64_t task_due_epoch;
    uint8_t open_tasks;
    char exam_title[64];
    int16_t exam_days;
    bool exam_valid;
    uint8_t alarm_count;
    bool quick_alarm_enabled;
    int64_t quick_alarm_epoch;
    uint32_t focus_remaining_seconds;
    uint32_t focus_today_seconds;
    uint16_t focus_cycles;
    uint8_t focus_status;
    char focus_subject[48];
    bool focus_completion_pending;
    char focus_task_title[64];
    char dorm_title[64];
    uint8_t open_dorm_items;
    char daily_quote[192];
    char daily_quote_source[96];
    char daily_poem_title[80];
    char daily_poem_author[80];
    char daily_poem[448];
    char daily_english[320];
    char daily_english_author[96];
    char daily_translation[512];
    uint8_t daily_view;
    bool daily_online;
    bool daily_refreshing;
    char reader_file[128];
    char reader_excerpt[384];
    uint32_t reader_offset;
    // Player readout. Kept as plain fields so the UI
    // component stays free of an audio dependency.
    char playback_name[256];
    uint32_t playback_elapsed_seconds;
    uint32_t playback_total_seconds;
    uint8_t playback_state;
    uint8_t volume_percent;
    bool muted;
    uint8_t playback_mode;
    bool playback_loading;
    bool playback_available;
    bool playback_sd_online;
    char playback_error[64];
    uint16_t playback_track_index; // 0xffff means no selected track.
    uint16_t playback_track_count;
    uint8_t player_control;
    bool player_library_view;
    uint16_t player_library_cursor;
    uint16_t player_library_top;
    char player_library_names[4][256];
    bool do_not_disturb;
    bool softap_enabled;
    char softap_ssid[33];
    char web_password[33];
    uint32_t ble_passkey;
    char power_state[20];
    bool microphone_active;
    bool alarm_ringing;
    bool reminder_ringing;
    char reminder_title[64];
    char reminder_detail[96];
    Page page;
};

esp_err_t initialize();
esp_err_t update(const DashboardState& state);

}  // namespace dormhub::ui
