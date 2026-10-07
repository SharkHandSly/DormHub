#include "dormhub/ui.hpp"

#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <cctype>
#include <algorithm>

#include "esp_check.h"
#include "esp_log.h"
#include "lvgl.h"
#include "lvgl_bsp.h"

extern "C" {
LV_FONT_DECLARE(dormhub_zh_10);
LV_FONT_DECLARE(dormhub_zh_16);
LV_FONT_DECLARE(dormhub_zh_24);
}

namespace dormhub::ui {
namespace {

constexpr char kTag[] = "ui";
constexpr lv_color_t kBlack = LV_COLOR_MAKE(0, 0, 0);
constexpr lv_color_t kWhite = LV_COLOR_MAKE(255, 255, 255);
lv_obj_t* s_clock;
lv_obj_t* s_status;
lv_obj_t* s_page;
lv_obj_t* s_title;
lv_obj_t* s_primary;
lv_obj_t* s_secondary;
lv_obj_t* s_detail;
lv_obj_t* s_footer;
lv_obj_t* s_alarm_overlay;
lv_obj_t* s_alert_title;
lv_obj_t* s_alert_help;
lv_obj_t* s_timetable_page;
lv_obj_t* s_timetable_table;
lv_obj_t* s_timetable_title;
lv_obj_t* s_music_page;
lv_obj_t* s_music_heading;
lv_obj_t* s_music_status;
lv_obj_t* s_music_player;
lv_obj_t* s_music_name;
lv_obj_t* s_music_metadata;
lv_obj_t* s_music_elapsed;
lv_obj_t* s_music_total;
lv_obj_t* s_music_progress;
lv_obj_t* s_music_volume;
lv_obj_t* s_music_mode;
lv_obj_t* s_music_notice;
struct PlayerButton { lv_obj_t* box; lv_obj_t* label; };
PlayerButton s_music_controls[static_cast<unsigned>(PlayerControl::kCount)];
lv_obj_t* s_music_library;
lv_obj_t* s_library_title;
lv_obj_t* s_library_summary;
lv_obj_t* s_library_notice;
lv_obj_t* s_library_empty;
PlayerButton s_library_rows[4];
lv_obj_t* s_library_positions[4];
PlayerButton s_library_refresh;
PlayerButton s_library_back;
bool s_current_cell_valid;
uint8_t s_current_cell_row;
uint8_t s_current_cell_day;

void highlight_course(lv_event_t* event) {
    if (!s_current_cell_valid) return;
    lv_draw_task_t* task = lv_event_get_draw_task(event);
    auto* descriptor = static_cast<lv_draw_dsc_base_t*>(lv_draw_task_get_draw_dsc(task));
    if (descriptor->part != LV_PART_ITEMS || descriptor->id1 != s_current_cell_row + 1U ||
        descriptor->id2 != s_current_cell_day + 2U) return;
    if (auto* fill = lv_draw_task_get_fill_dsc(task)) {
        fill->color = kBlack;
        fill->opa = LV_OPA_COVER;
    }
    if (auto* label = lv_draw_task_get_label_dsc(task)) label->color = kWhite;
}

bool validate_homepage_fonts(const lv_font_t* font, const char* name) {
    constexpr uint32_t required_glyphs[]{
        '0', ':', '/', '%', 'C', 'B', '|', '-', '+',
        0x00b0, 0x00b7, 0x2014, 0x2018, 0x2019, 0x201c, 0x201d,
        0x2026, 0x2103, 0x2192, 0x2713,  // ° · — ‘ ’ “ ” … ℃ → ✓
        0x3400,  // Rare imported CJK must retain the requested size
        0x9f98,  // 龘
        0x4e00,  // 一
        0x4e0b,  // 下
        0x4eca,  // 今
        0x529e,  // 办
        0x5206,  // 分
        0x53e5,  // 句
        0x5f85,  // 待
        0x65e5,  // 日
        0x6708,  // 月
        0x6bcf,  // 每
        0x8282,  // 节
        0x8bfe,  // 课
        0x91d1,  // 金
        0x9875,  // 页
        0x9996,  // 首
        0x9009,  // 选
        0xff08,  // （
        0xff09,  // ）
    };
    bool complete = true;
    for (const uint32_t codepoint : required_glyphs) {
        lv_font_glyph_dsc_t glyph{};
        if (!lv_font_get_glyph_dsc(font, &glyph, codepoint, 0) || glyph.is_placeholder) {
            ESP_LOGE(kTag, "%s missing glyph U+%04lX", name,
                     static_cast<unsigned long>(codepoint));
            complete = false;
        }
    }
    lv_font_glyph_dsc_t cjk{};
    if (!lv_font_get_glyph_dsc(font, &cjk, 0x3400, 0) ||
        cjk.adv_w != (font == &dormhub_zh_24 ? 24 : font == &dormhub_zh_16 ? 16 : 10)) {
        ESP_LOGE(kTag, "%s CJK em size mismatch", name);
        complete = false;
    }
    return complete;
}

void style_base(lv_obj_t* object) {
    lv_obj_remove_style_all(object);
    lv_obj_set_style_bg_color(object, kWhite, 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(object, kBlack, 0);
}

lv_obj_t* make_label(lv_obj_t* parent, int x, int y, const lv_font_t* font) {
    lv_obj_t* label = lv_label_create(parent);
    style_base(label);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_pos(label, x, y);
    return label;
}

void make_line(lv_obj_t* parent, int x, int y, int width, int height) {
    lv_obj_t* line = lv_obj_create(parent);
    style_base(line);
    lv_obj_set_pos(line, x, y);
    lv_obj_set_size(line, width, height);
    lv_obj_set_style_bg_color(line, kBlack, 0);
}

lv_obj_t* make_panel(lv_obj_t* parent, int x, int y, int width, int height) {
    lv_obj_t* panel = lv_obj_create(parent);
    style_base(panel);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(panel, x, y);
    lv_obj_set_size(panel, width, height);
    lv_obj_set_style_pad_all(panel, 0, 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    return panel;
}

lv_obj_t* make_fixed_label(lv_obj_t* parent, int x, int y, int width, int height,
                           const lv_font_t* font) {
    lv_obj_t* label = make_label(parent, x, y, font);
    lv_obj_set_size(label, width, height);
    lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
    return label;
}

PlayerButton make_player_button(lv_obj_t* parent, int x, int y,
                                int width, int height, const char* text) {
    PlayerButton button{};
    button.box = make_panel(parent, x, y, width, height);
    lv_obj_set_style_border_width(button.box, 1, 0);
    lv_obj_set_style_border_color(button.box, kBlack, 0);
    button.label = make_fixed_label(button.box, 8, (height - 20) / 2,
                                    width - 16, 20, &dormhub_zh_16);
    lv_label_set_text(button.label, text);
    return button;
}

void select_player_button(const PlayerButton& button, bool selected) {
    lv_obj_set_style_bg_color(button.box, selected ? kBlack : kWhite, 0);
    lv_obj_set_style_bg_color(button.label, selected ? kBlack : kWhite, 0);
    lv_obj_set_style_text_color(button.label, selected ? kWhite : kBlack, 0);
}

void create_music_page(lv_obj_t* screen) {
    s_music_page = make_panel(screen, 0, 0, 400, 300);
    s_music_heading = make_fixed_label(s_music_page, 14, 9, 220, 20, &dormhub_zh_16);
    s_music_status = make_fixed_label(s_music_page, 248, 10, 138, 20, &dormhub_zh_16);
    lv_obj_set_style_text_align(s_music_status, LV_TEXT_ALIGN_RIGHT, 0);
    make_line(s_music_page, 14, 34, 372, 1);

    s_music_player = make_panel(s_music_page, 0, 35, 400, 235);
    s_music_name = make_fixed_label(s_music_player, 14, 7, 372, 32, &dormhub_zh_24);
    lv_label_set_long_mode(s_music_name, LV_LABEL_LONG_SCROLL_CIRCULAR);
    s_music_metadata = make_fixed_label(s_music_player, 14, 42, 372, 20, &dormhub_zh_16);
    s_music_elapsed = make_fixed_label(s_music_player, 14, 64, 166, 30, &dormhub_zh_24);
    s_music_total = make_fixed_label(s_music_player, 186, 70, 200, 20, &dormhub_zh_16);
    lv_obj_set_style_text_align(s_music_total, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_t* progress_frame = make_panel(s_music_player, 14, 98, 372, 8);
    lv_obj_set_style_border_width(progress_frame, 1, 0);
    lv_obj_set_style_border_color(progress_frame, kBlack, 0);
    s_music_progress = make_panel(progress_frame, 0, 0, 0, 6);
    lv_obj_set_style_bg_color(s_music_progress, kBlack, 0);
    s_music_volume = make_fixed_label(s_music_player, 14, 114, 198, 20, &dormhub_zh_16);
    s_music_mode = make_fixed_label(s_music_player, 212, 114, 174, 20, &dormhub_zh_16);
    lv_obj_set_style_text_align(s_music_mode, LV_TEXT_ALIGN_RIGHT, 0);
    s_music_notice = make_fixed_label(s_music_player, 14, 138, 372, 14, &dormhub_zh_10);
    lv_label_set_long_mode(s_music_notice, LV_LABEL_LONG_SCROLL_CIRCULAR);

    constexpr const char* controls[]{
        "播放", "上一首", "下一首", "-10秒", "+10秒", "音量-", "音量+", "静音",
        "模式", "曲库", "停止", "概览",
    };
    static_assert(sizeof(controls) / sizeof(controls[0]) ==
                  static_cast<unsigned>(PlayerControl::kCount));
    for (unsigned i = 0; i < static_cast<unsigned>(PlayerControl::kCount); ++i) {
        s_music_controls[i] = make_player_button(s_music_player,
            14 + static_cast<int>(i % 4) * 93, 157 + static_cast<int>(i / 4) * 26,
            93, 26, controls[i]);
    }

    s_music_library = make_panel(s_music_page, 0, 35, 400, 235);
    s_library_title = make_fixed_label(s_music_library, 14, 7, 372, 32, &dormhub_zh_24);
    s_library_summary = make_fixed_label(s_music_library, 14, 39, 372, 20, &dormhub_zh_16);
    s_library_notice = make_fixed_label(s_music_library, 14, 61, 372, 13, &dormhub_zh_10);
    lv_label_set_long_mode(s_library_notice, LV_LABEL_LONG_SCROLL_CIRCULAR);
    s_library_empty = make_fixed_label(s_music_library, 14, 82, 372, 96, &dormhub_zh_16);
    lv_label_set_long_mode(s_library_empty, LV_LABEL_LONG_WRAP);
    for (unsigned i = 0; i < 4; ++i) {
        s_library_rows[i] = make_player_button(s_music_library,
            14, 74 + static_cast<int>(i) * 32, 372, 32, "");
        lv_obj_set_pos(s_library_rows[i].label, 42, 6);
        lv_obj_set_size(s_library_rows[i].label, 320, 20);
        s_library_positions[i] = make_fixed_label(s_library_rows[i].box,
            6, 9, 32, 14, &dormhub_zh_10);
    }
    s_library_refresh = make_player_button(s_music_library, 14, 208, 182, 27, "刷新曲库");
    s_library_back = make_player_button(s_music_library, 204, 208, 182, 27, "返回播放");
    make_line(s_music_page, 14, 276, 372, 1);
    auto* help = make_fixed_label(s_music_page, 14, 284, 372, 14, &dormhub_zh_10);
    lv_label_set_text(help, "单击选择  双击执行  长按概览");
    lv_obj_add_flag(s_music_page, LV_OBJ_FLAG_HIDDEN);
}

const char* playback_format(const char* name) {
    const char* extension = std::strrchr(name, '.');
    if (!extension || std::strlen(extension) != 4) return "音频";
    const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(extension[1])));
    const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(extension[2])));
    const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(extension[3])));
    if (a == 'm' && b == 'p' && c == '3') return "MP3";
    if (a == 'w' && b == 'a' && c == 'v') return "WAV";
    return "音频";
}

void format_player_time(char* text, size_t size, uint32_t seconds) {
    if (seconds >= 3600) {
        std::snprintf(text, size, "%lu:%02lu:%02lu",
                      static_cast<unsigned long>(seconds / 3600),
                      static_cast<unsigned long>((seconds / 60) % 60),
                      static_cast<unsigned long>(seconds % 60));
    } else {
        std::snprintf(text, size, "%02lu:%02lu",
                      static_cast<unsigned long>(seconds / 60),
                      static_cast<unsigned long>(seconds % 60));
    }
}

void set_player_text(lv_obj_t* label, const char* text) {
    // LVGL rebuilds text storage and refreshes animations on every assignment.
    // Keep stable labels intact while the elapsed-time readout updates at 1 Hz.
    if (std::strcmp(lv_label_get_text(label), text) != 0) lv_label_set_text(label, text);
}

void update_music(const DashboardState& state) {
    char text[192]{};
    set_player_text(s_music_heading, state.player_library_view ? "音乐播放器 / 曲库" : "音乐播放器");
    char battery[16]{};
    if (state.battery_valid) std::snprintf(battery, sizeof(battery), "%u%%", state.battery_percent);
    else std::snprintf(battery, sizeof(battery), "--");
    if (state.time_valid) std::snprintf(text, sizeof(text), "%02d:%02d  电%s",
        state.local_time.tm_hour, state.local_time.tm_min, battery);
    else std::snprintf(text, sizeof(text), "--:--  电%s", battery);
    set_player_text(s_music_status, text);
    if (state.player_library_view) {
        lv_obj_add_flag(s_music_player, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_music_library, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(s_music_player, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_music_library, LV_OBJ_FLAG_HIDDEN);
    }

    const bool has_name = state.playback_name[0] != '\0';
    const char* empty_title = state.playback_sd_online ? "曲库为空" : "未检测到SD卡";
    set_player_text(s_music_name, has_name ? state.playback_name :
        state.playback_track_count > 0 ? "选择音乐开始播放" : empty_title);
    const char* playback_status = state.playback_loading ? "正在载入" :
        state.playback_state == 1 ? "正在播放" : state.playback_state == 2 ? "已暂停" : "已停止";
    if (state.playback_track_count > 0 && state.playback_track_index < state.playback_track_count) {
        std::snprintf(text, sizeof(text), "%s  %s  %u / %u", playback_status,
                      playback_format(state.playback_name), state.playback_track_index + 1,
                      state.playback_track_count);
    } else if (state.playback_track_count > 0) {
        std::snprintf(text, sizeof(text), "%s  共%u首", playback_status, state.playback_track_count);
    } else std::snprintf(text, sizeof(text), "%s  MP3 / WAV", playback_status);
    set_player_text(s_music_metadata, text);
    format_player_time(text, sizeof(text), state.playback_elapsed_seconds);
    set_player_text(s_music_elapsed, text);
    char duration[32]{};
    format_player_time(duration, sizeof(duration), state.playback_total_seconds);
    std::snprintf(text, sizeof(text), "时长 %s", state.playback_total_seconds > 0 ? duration : "未知");
    set_player_text(s_music_total, text);
    const uint32_t progress_width = state.playback_total_seconds > 0
        ? static_cast<uint32_t>(std::min<uint64_t>(370,
            static_cast<uint64_t>(state.playback_elapsed_seconds) * 370 / state.playback_total_seconds))
        : 0;
    lv_obj_set_width(s_music_progress, static_cast<int32_t>(progress_width));
    std::snprintf(text, sizeof(text), "音量%u%%  %s", std::min<unsigned>(state.volume_percent, 100),
                  state.muted ? "静音" : "有声");
    set_player_text(s_music_volume, text);
    constexpr const char* modes[]{"顺序播放", "单曲循环", "列表循环", "随机播放"};
    set_player_text(s_music_mode, modes[state.playback_mode < 4 ? state.playback_mode : 0]);
    const char* notice = state.playback_error[0] != '\0' ? state.playback_error :
        !state.playback_available ? "音频暂不可用，请检查设备" :
        !state.playback_sd_online ? "插入SD卡后，在曲库中刷新" :
        state.playback_track_count == 0 ? "将 MP3 / WAV 放入 /assets/audio，再刷新曲库" :
        state.playback_loading ? "正在读取音频，请稍候" : "双击执行当前黑底选项";
    set_player_text(s_music_notice, notice);
    const auto play_pause = static_cast<unsigned>(PlayerControl::kPlayPause);
    set_player_text(s_music_controls[play_pause].label,
        state.playback_state == 1 ? "暂停" : state.playback_state == 2 ? "继续" : "播放");
    set_player_text(s_music_controls[static_cast<unsigned>(PlayerControl::kMute)].label,
        state.muted ? "取消静音" : "静音");
    for (unsigned i = 0; i < static_cast<unsigned>(PlayerControl::kCount); ++i) {
        select_player_button(s_music_controls[i], i == state.player_control);
    }

    set_player_text(s_library_title, state.playback_track_count > 0 ? "本地曲库" : empty_title);
    std::snprintf(text, sizeof(text), "%s  共%u首  MP3 / WAV",
                  state.playback_sd_online ? "SD在线" : "SD离线", state.playback_track_count);
    set_player_text(s_library_summary, text);
    set_player_text(s_library_notice, state.playback_error[0] != '\0'
        ? state.playback_error : state.playback_track_count > 0 ? "选择曲目后双击播放"
        : state.playback_sd_online ? "双击刷新可重新扫描SD卡" : "插入SD卡后双击刷新");
    set_player_text(s_library_empty, state.playback_sd_online
        ? "将 MP3 / WAV 存入SD卡 /assets/audio\n然后选择下方的刷新曲库"
        : "请插入SD卡\n然后选择下方的刷新曲库");
    if (state.playback_track_count == 0) lv_obj_remove_flag(s_library_empty, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_library_empty, LV_OBJ_FLAG_HIDDEN);
    for (unsigned row = 0; row < 4; ++row) {
        const uint32_t index = static_cast<uint32_t>(state.player_library_top) + row;
        const bool present = index < state.playback_track_count;
        if (present) lv_obj_remove_flag(s_library_rows[row].box, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_library_rows[row].box, LV_OBJ_FLAG_HIDDEN);
        set_player_text(s_library_rows[row].label, state.player_library_names[row]);
        const bool selected = present && index == state.player_library_cursor;
        select_player_button(s_library_rows[row], selected);
        const auto long_mode = selected ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_CLIP;
        if (lv_label_get_long_mode(s_library_rows[row].label) != long_mode)
            lv_label_set_long_mode(s_library_rows[row].label, long_mode);
        std::snprintf(text, sizeof(text), "%03lu", static_cast<unsigned long>(index + 1));
        set_player_text(s_library_positions[row], text);
        lv_obj_set_style_bg_color(s_library_positions[row], selected ? kBlack : kWhite, 0);
        lv_obj_set_style_text_color(s_library_positions[row], selected ? kWhite : kBlack, 0);
    }
    select_player_button(s_library_refresh, state.player_library_cursor == state.playback_track_count);
    select_player_button(s_library_back,
        static_cast<uint32_t>(state.player_library_cursor) == static_cast<uint32_t>(state.playback_track_count) + 1);
}

void create_timetable_page(lv_obj_t* screen) {
    constexpr int kTitleHeight = 18;
    constexpr int kTimeWidth = 62;
    constexpr int kPeriodWidth = 43;
    constexpr int kDayWidth = (400 - kTimeWidth - kPeriodWidth) / kTimetableDays;
    // Every day shares one bell schedule, so there is no separate Saturday
    // time column; the freed width goes to the time and day columns.
    constexpr int kLastColumn = kTimetableDays + 1;
    constexpr int kTableWidth =
        kTimeWidth + kPeriodWidth + kTimetableDays * kDayWidth;

    s_timetable_page = lv_obj_create(screen);
    style_base(s_timetable_page);
    lv_obj_clear_flag(s_timetable_page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(s_timetable_page, 0, 0);
    lv_obj_set_size(s_timetable_page, 400, 300);
    lv_obj_set_style_pad_all(s_timetable_page, 0, 0);
    lv_obj_set_style_border_width(s_timetable_page, 0, 0);

    s_timetable_title = make_label(s_timetable_page, 0, 0, &dormhub_zh_16);
    lv_obj_set_size(s_timetable_title, kTableWidth, kTitleHeight);
    lv_obj_set_style_text_align(s_timetable_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_timetable_title, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_timetable_title, "本周课表 · 双击查看逐门详情");

    s_timetable_table = lv_table_create(s_timetable_page);
    lv_obj_add_flag(s_timetable_table, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
    lv_obj_add_event_cb(s_timetable_table, highlight_course, LV_EVENT_DRAW_TASK_ADDED, nullptr);
    lv_obj_remove_style_all(s_timetable_table);
    lv_obj_clear_flag(s_timetable_table, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(s_timetable_table, 0, kTitleHeight);
    lv_obj_set_size(s_timetable_table, kTableWidth, 300 - kTitleHeight);
    lv_obj_set_style_bg_color(s_timetable_table, kWhite, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_timetable_table, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_timetable_table, kWhite, LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(s_timetable_table, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_text_color(s_timetable_table, kBlack, LV_PART_ITEMS);
    lv_obj_set_style_text_font(s_timetable_table, &dormhub_zh_10, LV_PART_ITEMS);
    lv_obj_set_style_text_align(s_timetable_table, LV_TEXT_ALIGN_CENTER, LV_PART_ITEMS);
    lv_obj_set_style_pad_all(s_timetable_table, 1, LV_PART_ITEMS);
    lv_obj_set_style_pad_left(s_timetable_table, 0, LV_PART_ITEMS);
    lv_obj_set_style_pad_right(s_timetable_table, 0, LV_PART_ITEMS);
    lv_obj_set_style_border_color(s_timetable_table, kBlack, LV_PART_ITEMS);
    lv_obj_set_style_border_width(s_timetable_table, 1, LV_PART_ITEMS);
    lv_obj_set_style_radius(s_timetable_table, 0, LV_PART_ITEMS);
    lv_obj_set_style_min_height(s_timetable_table, 16, LV_PART_ITEMS);
    lv_obj_set_style_max_height(s_timetable_table, 16, LV_PART_ITEMS);
    lv_table_set_row_count(s_timetable_table, 17);
    lv_table_set_column_count(s_timetable_table, kLastColumn + 1);
    lv_table_set_column_width(s_timetable_table, 0, kTimeWidth);
    lv_table_set_column_width(s_timetable_table, 1, kPeriodWidth);
    for (uint8_t day = 0; day < kTimetableDays; ++day) {
        lv_table_set_column_width(s_timetable_table, day + 2, kDayWidth);
    }

    lv_table_set_cell_value(s_timetable_table, 0, 0, "作息时间");
    lv_table_set_cell_value(s_timetable_table, 0, 1, "节次");
    constexpr const char* day_names[kTimetableDays]{
        "周一", "周二", "周三", "周四", "周五", "周六", "周日",
    };
    for (uint8_t day = 0; day < kTimetableDays; ++day) {
        lv_table_set_cell_value(s_timetable_table, 0, day + 2, day_names[day]);
    }

    constexpr const char* row_times[16]{
        "7:00-7:20",   "7:20-8:00",   "8:10-8:50",   "9:00-9:45",
        "9:45-10:20",  "10:20-11:05", "11:15-12:00", "12:00-14:30",
        "14:30-14:40", "14:40-15:25", "15:40-16:25", "16:35-17:20",
        "17:20-17:45", "17:45-18:30", "18:30-19:25", "19:25-22:30",
    };
    constexpr const char* row_names[16]{
        "早读", "第一节", "第二节", "第三节", "第四节", "第五节", "第六节", "午休",
        "预备", "第七节", "第八节", "第九节", "第十节", "第十一节", "用餐", "晚自习",
    };
    for (uint8_t row = 0; row < 16; ++row) {
        const uint8_t table_row = row + 1;
        lv_table_set_cell_value(s_timetable_table, table_row, 0, row_times[row]);
        lv_table_set_cell_value(s_timetable_table, table_row, 1, row_names[row]);
        for (uint8_t day = 0; day < kTimetableDays; ++day) {
            lv_table_set_cell_value(s_timetable_table, table_row, day + 2, "");
        }
        // Date-specific meals, study periods and cancellations use ordinary
        // cells too; merging them would hide whole-day rules.
    }
    lv_obj_add_flag(s_timetable_page, LV_OBJ_FLAG_HIDDEN);
}

void show_timetable(bool visible) {
    lv_obj_t* standard_objects[]{s_clock, s_status, s_page, s_title,
                                 s_primary, s_secondary, s_detail, s_footer};
    for (lv_obj_t* object : standard_objects) {
        if (visible) lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(object, LV_OBJ_FLAG_HIDDEN);
    }
    if (visible) lv_obj_remove_flag(s_timetable_page, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_timetable_page, LV_OBJ_FLAG_HIDDEN);
}

void show_music(bool visible) {
    if (!visible) {
        lv_obj_add_flag(s_music_page, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(s_music_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t* standard_objects[]{s_clock, s_status, s_page, s_title,
                                 s_primary, s_secondary, s_detail, s_footer};
    for (lv_obj_t* object : standard_objects) lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_timetable_page, LV_OBJ_FLAG_HIDDEN);
}

void create_page() {
    lv_obj_t* screen = lv_screen_active();
    style_base(screen);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    s_clock = make_label(screen, 14, 9, &dormhub_zh_24);
    lv_obj_set_width(s_clock, 240);
    lv_label_set_long_mode(s_clock, LV_LABEL_LONG_CLIP);
    s_status = make_label(screen, 260, 14, &dormhub_zh_16);
    lv_obj_set_width(s_status, 126);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_RIGHT, 0);
    make_line(screen, 14, 43, 372, 2);
    s_page = make_label(screen, 14, 57, &dormhub_zh_16);
    s_title = make_label(screen, 14, 83, &dormhub_zh_24);
    lv_obj_set_width(s_title, 372);
    lv_obj_set_height(s_title, 34);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
    // Primary content is user-editable/imported. Use the complete CJK face so
    // arbitrary Chinese course, task and document names never render as boxes.
    s_primary = make_label(screen, 14, 125, &dormhub_zh_16);
    lv_obj_set_width(s_primary, 372);
    s_secondary = make_label(screen, 14, 163, &dormhub_zh_16);
    lv_obj_set_width(s_secondary, 372);
    s_detail = make_label(screen, 14, 197, &dormhub_zh_16);
    lv_obj_set_width(s_detail, 372);
    make_line(screen, 14, 249, 372, 2);
    s_footer = make_label(screen, 14, 264, &dormhub_zh_16);
    lv_label_set_text(s_footer, "单击切页  双击操作  长按语音");

    create_timetable_page(screen);
    create_music_page(screen);

    s_alarm_overlay = lv_obj_create(screen);
    style_base(s_alarm_overlay);
    lv_obj_set_pos(s_alarm_overlay, 28, 70);
    lv_obj_set_size(s_alarm_overlay, 344, 160);
    lv_obj_set_style_border_color(s_alarm_overlay, kBlack, 0);
    lv_obj_set_style_border_width(s_alarm_overlay, 5, 0);
    s_alert_title = make_label(s_alarm_overlay, 24, 29, &dormhub_zh_24);
    lv_obj_set_width(s_alert_title, 296);
    lv_obj_set_height(s_alert_title, 34);
    lv_label_set_long_mode(s_alert_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(s_alert_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(s_alert_title, "闹钟提醒");
    s_alert_help = make_label(s_alarm_overlay, 24, 83, &dormhub_zh_16);
    lv_obj_set_width(s_alert_help, 296);
    lv_obj_set_style_text_align(s_alert_help, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(s_alert_help, "单击稍后提醒  长按关闭");
    lv_obj_add_flag(s_alarm_overlay, LV_OBJ_FLAG_HIDDEN);
}

const char* page_name(Page page) {
    constexpr const char* names[]{"首页", "音乐", "课表", "任务", "专注", "环境", "工具", "每日", "阅读", "设置"};
    const unsigned index = static_cast<unsigned>(page);
    return index < static_cast<unsigned>(Page::kCount) ? names[index] : "首页";
}

const char* weekday_name(int weekday) {
    constexpr const char* days[]{"周日", "周一", "周二", "周三", "周四", "周五", "周六"};
    return weekday >= 0 && weekday < 7 ? days[weekday] : "星期未知";
}

const char* focus_name(uint8_t status) {
    constexpr const char* names[]{"准备开始", "专注中", "已暂停", "休息中"};
    return status < 4 ? names[status] : "准备开始";
}

}  // namespace

esp_err_t initialize() {
    ESP_RETURN_ON_ERROR(UiPort_Init(), kTag, "Display/UI port init failed");
    ESP_RETURN_ON_FALSE(validate_homepage_fonts(&dormhub_zh_10, "dormhub_zh_10") &&
                            validate_homepage_fonts(&dormhub_zh_16, "dormhub_zh_16") &&
                            validate_homepage_fonts(&dormhub_zh_24, "dormhub_zh_24"),
                        ESP_ERR_NOT_FOUND, kTag, "UI font validation failed");
    ESP_RETURN_ON_FALSE(UiPort_Lock(1000), ESP_ERR_TIMEOUT, kTag,
                        "Timed out waiting for LVGL lock");
    create_page();
    UiPort_Unlock();
    ESP_LOGI(kTag, "DormHub ten-page Chinese interface created");
    return ESP_OK;
}

esp_err_t update(const DashboardState& state) {
    ESP_RETURN_ON_FALSE(s_clock != nullptr, ESP_ERR_INVALID_STATE, kTag,
                        "UI is not initialized");
    ESP_RETURN_ON_FALSE(UiPort_Lock(1000), ESP_ERR_TIMEOUT, kTag,
                        "Timed out waiting for LVGL lock");
    const bool timetable_visible =
        state.page == Page::kTimetable && state.schedule_overview_mode;
    show_timetable(timetable_visible);
    const bool music_visible = state.page == Page::kMusic;
    show_music(music_visible);
    if (music_visible) update_music(state);
    if (timetable_visible) {
        s_current_cell_valid = state.schedule_current_valid;
        s_current_cell_row = state.schedule_current_row;
        s_current_cell_day = state.schedule_current_day;
        char heading[128]{};
        if (state.course_is_current) {
            std::snprintf(heading, sizeof(heading), "上课中 · 距下课%ld分钟 · 双击详情",
                          static_cast<long>(state.course_countdown_minutes));
        } else if (state.schedule_extra_count > 0) {
            std::snprintf(heading, sizeof(heading), "本周课表 · 另有%u门 · 双击详情",
                          state.schedule_extra_count);
        } else std::snprintf(heading, sizeof(heading), "本周课表 · 第%d周 · 双击详情", state.semester_week);
        lv_label_set_text(s_timetable_title, heading);
        for (uint8_t day = 0; day < kTimetableDays; ++day) {
            if (state.schedule_day_labels[day][0] != '\0') {
                lv_table_set_cell_value(s_timetable_table, 0, day + 2, state.schedule_day_labels[day]);
            }
        }
        for (uint8_t row = 0; row < kTimetableSubjectRows; ++row) {
            for (uint8_t day = 0; day < kTimetableDays; ++day) {
                lv_table_set_cell_value(s_timetable_table, row + 1, day + 2,
                                        state.schedule_subjects[row][day]);
            }
        }
    }
    char text[sizeof(state.playback_name) + 64]{};
    if (state.time_valid) {
        std::snprintf(text, sizeof(text), "%02d:%02d %d月%d日 %s",
                      state.local_time.tm_hour, state.local_time.tm_min,
                      state.local_time.tm_mon + 1, state.local_time.tm_mday,
                      weekday_name(state.local_time.tm_wday));
    } else {
        std::snprintf(text, sizeof(text), "--:--  时钟异常");
    }
    lv_label_set_text(s_clock, text);
    if (state.environment_valid && state.battery_valid) {
        std::snprintf(text, sizeof(text), "%ldC %lu%% 电%u%%",
                      static_cast<long>((state.temperature_centi_c +
                                         (state.temperature_centi_c >= 0 ? 50 : -50)) / 100),
                      static_cast<unsigned long>(state.humidity_centi_percent / 100),
                      state.battery_percent);
    } else {
        std::snprintf(text, sizeof(text), "环境-- 电%s",
                      state.battery_valid ? "正常" : "--");
    }
    lv_label_set_text(s_status, text);
    std::snprintf(text, sizeof(text), "%s  /  第 %d 周", page_name(state.page),
                  state.semester_week);
    lv_label_set_text(s_page, text);
    lv_label_set_text(s_footer, state.page == Page::kHome
        ? "单击切页  双击音乐  长按语音"
        : "单击切页  双击操作  长按语音");
    const bool settings_playback = state.page == Page::kSettings &&
        state.playback_state != 0 && state.playback_name[0] != '\0';
    if (lv_obj_get_style_y(s_primary, LV_PART_MAIN) != 125) lv_obj_set_y(s_primary, 125);
    const int32_t primary_height = settings_playback ? 28 : LV_SIZE_CONTENT;
    if (lv_obj_get_style_height(s_primary, LV_PART_MAIN) != primary_height)
        lv_obj_set_height(s_primary, primary_height);
    const auto primary_mode = settings_playback ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_WRAP;
    if (lv_label_get_long_mode(s_primary) != primary_mode)
        lv_label_set_long_mode(s_primary, primary_mode);
    lv_obj_set_y(s_detail, 197);

    switch (state.page) {
        case Page::kMusic:
            // The dedicated player includes the main readout and its library.
            break;
        case Page::kHome:
            if (state.alarm_ringing) {
                lv_label_set_text(s_title, "闹钟正在提醒");
                lv_label_set_text(s_primary, "请起床 / 请处理提醒");
                lv_label_set_text(s_secondary, "单击稍后提醒，长按关闭");
            } else if (state.focus_status == 1 || state.focus_status == 3) {
                lv_label_set_text(s_title, state.focus_status == 1 ? "正在专注" : "正在休息");
                std::snprintf(text, sizeof(text), "%s  %02lu:%02lu", state.focus_subject,
                              static_cast<unsigned long>(state.focus_remaining_seconds / 60),
                              static_cast<unsigned long>(state.focus_remaining_seconds % 60));
                lv_label_set_text(s_primary, text);
                lv_label_set_text(s_secondary, "保持节奏，完成当前阶段");
            } else if (state.course_valid && (state.course_is_current || state.course_countdown_minutes <= 120)) {
                lv_label_set_text(s_title, state.course_is_current ? "正在上课" : "下一节课");
                lv_label_set_text(s_primary, state.course_name);
                const char* countdown = state.course_is_current ? "距下课" : "还有";
                if (state.course_room[0] != '\0') {
                    std::snprintf(text, sizeof(text), "%02u:%02u-%02u:%02u  %s  %s%ld分钟",
                                  state.course_start_minute / 60,
                                  state.course_start_minute % 60,
                                  state.course_end_minute / 60,
                                  state.course_end_minute % 60, state.course_room, countdown,
                                  static_cast<long>(state.course_countdown_minutes));
                } else {
                    std::snprintf(text, sizeof(text), "%02u:%02u-%02u:%02u  %s%ld分钟",
                                  state.course_start_minute / 60,
                                  state.course_start_minute % 60,
                                  state.course_end_minute / 60,
                                  state.course_end_minute % 60, countdown,
                                  static_cast<long>(state.course_countdown_minutes));
                }
                lv_label_set_text(s_secondary, text);
            } else if (state.local_time.tm_hour >= 18) {
                lv_label_set_text(s_title, "明日课程");
                lv_label_set_text(s_primary, state.tomorrow_course_count > 0
                    ? state.tomorrow_course_name : "明日没有课程");
                std::snprintf(text, sizeof(text), "共%u项 · 首项 %02u:%02u", state.tomorrow_course_count,
                              state.tomorrow_course_start_minute / 60,
                              state.tomorrow_course_start_minute % 60);
                lv_label_set_text(s_secondary, state.tomorrow_course_count > 0 ? text : "提前安排明日学习");
            } else if (state.exam_valid) {
                lv_label_set_text(s_title, "考试倒计时");
                lv_label_set_text(s_primary, state.exam_title);
                std::snprintf(text, sizeof(text), "还有 %d 天", state.exam_days);
                lv_label_set_text(s_secondary, text);
            } else if (state.open_tasks > 0) {
                lv_label_set_text(s_title, "今日待办");
                lv_label_set_text(s_primary, state.task_title);
                std::snprintf(text, sizeof(text), "%s  剩余 %u 项", state.task_type, state.open_tasks);
                lv_label_set_text(s_secondary, text);
            } else {
                lv_label_set_text(s_title, "宿舍环境");
                std::snprintf(text, sizeof(text), "%ld.%02ld°C  %lu%%RH  %s",
                              static_cast<long>(state.temperature_centi_c / 100),
                              static_cast<long>(std::abs(state.temperature_centi_c % 100)),
                              static_cast<unsigned long>(state.humidity_centi_percent / 100),
                              state.comfort);
                lv_label_set_text(s_primary, text);
                lv_label_set_text(s_secondary, "当前没有紧急事项");
            }
            std::snprintf(text, sizeof(text), "待办%u  闹钟%u  今日专注%lu分钟  %s",
                          state.open_tasks, state.alarm_count,
                          static_cast<unsigned long>(state.focus_today_seconds / 60),
                          state.power_state);
            lv_label_set_text(s_detail, text);
            break;
        case Page::kTimetable:
            if (state.schedule_overview_mode) {
                // The dedicated full-screen grid is updated above. Keep the
                // ordinary page widgets hidden until detailed mode is opened.
                break;
            }
            std::snprintf(text, sizeof(text), "本周课程 %u / %u",
                          state.schedule_count == 0 ? 0 : state.schedule_position + 1,
                          state.schedule_count);
            lv_label_set_text(s_title, text);
            lv_label_set_text(s_primary, state.schedule_count > 0 ? state.schedule_name : "暂无课程");
            if (state.schedule_count > 0) {
                const char* day = weekday_name(state.schedule_weekday);
                const time_t date = static_cast<time_t>(state.schedule_date);
                std::tm actual_date{};
                localtime_r(&date, &actual_date);
                if (state.schedule_room[0] != '\0') {
                    std::snprintf(text, sizeof(text), "%d/%d %s %02u:%02u-%02u:%02u  %s",
                                  actual_date.tm_mon + 1, actual_date.tm_mday, day,
                                  state.schedule_start_minute / 60,
                                  state.schedule_start_minute % 60,
                                  state.schedule_end_minute / 60,
                                  state.schedule_end_minute % 60, state.schedule_room);
                } else {
                    std::snprintf(text, sizeof(text), "%d/%d %s %02u:%02u-%02u:%02u",
                                  actual_date.tm_mon + 1, actual_date.tm_mday, day,
                                  state.schedule_start_minute / 60,
                                  state.schedule_start_minute % 60,
                                  state.schedule_end_minute / 60,
                                  state.schedule_end_minute % 60);
                }
            } else {
                std::snprintf(text, sizeof(text), "离线课表已就绪");
            }
            lv_label_set_text(s_secondary, text);
            lv_label_set_text(s_detail, state.schedule_temporary_change
                ? "临时安排 · 双击下一门，一圈后返回全览"
                : "双击下一门，一圈后返回全览");
            break;
        case Page::kTasks:
            lv_label_set_text(s_title, "任务 / 作业 / 考试 / 日程");
            lv_label_set_text(s_primary, state.open_tasks > 0 ? state.task_title : "全部任务已完成");
            std::snprintf(text, sizeof(text), "%s  剩余 %u 项", state.task_type, state.open_tasks);
            lv_label_set_text(s_secondary, text);
            lv_label_set_text(s_detail, "双击从此任务开始专注 · 完成可用管理页");
            break;
        case Page::kFocus:
            lv_label_set_text(s_title, focus_name(state.focus_status));
            std::snprintf(text, sizeof(text), "%02lu:%02lu",
                          static_cast<unsigned long>(state.focus_remaining_seconds / 60),
                          static_cast<unsigned long>(state.focus_remaining_seconds % 60));
            lv_label_set_text(s_primary, text);
            std::snprintf(text, sizeof(text), "完成 %u 轮  |  今日 %lu 分钟", state.focus_cycles,
                          static_cast<unsigned long>(state.focus_today_seconds / 60));
            lv_label_set_text(s_secondary, text);
            std::snprintf(text, sizeof(text), state.focus_status == 0
                                                   ? "科目 %s  |  双击开始"
                                                   : "科目 %s  |  双击暂停/继续",
                          state.focus_subject);
            lv_label_set_text(s_detail, text);
            break;
        case Page::kEnvironment:
            lv_label_set_text(s_title, "温湿度与舒适度");
            std::snprintf(text, sizeof(text), "%ld.%02ld°C  %lu.%02lu%%RH",
                          static_cast<long>(state.temperature_centi_c / 100),
                          static_cast<long>(std::abs(state.temperature_centi_c % 100)),
                          static_cast<unsigned long>(state.humidity_centi_percent / 100),
                          static_cast<unsigned long>(state.humidity_centi_percent % 100));
            lv_label_set_text(s_primary, state.environment_valid ? text : "传感器暂不可用");
            std::snprintf(text, sizeof(text), "露点 %ld.%02ld°C  %s",
                          static_cast<long>(state.dewpoint_centi_c / 100),
                          static_cast<long>(std::abs(state.dewpoint_centi_c % 100)), state.comfort);
            lv_label_set_text(s_secondary, text);
            std::snprintf(text, sizeof(text), "24小时 %ld.%02ld~%ld.%02ld°C  7天 %ld.%02ld~%ld.%02ld°C",
                          static_cast<long>(state.temperature_24h_min / 100),
                          static_cast<long>(std::abs(state.temperature_24h_min % 100)),
                          static_cast<long>(state.temperature_24h_max / 100),
                          static_cast<long>(std::abs(state.temperature_24h_max % 100)),
                          static_cast<long>(state.temperature_7d_min / 100),
                          static_cast<long>(std::abs(state.temperature_7d_min % 100)),
                          static_cast<long>(state.temperature_7d_max / 100),
                          static_cast<long>(std::abs(state.temperature_7d_max % 100)));
            lv_label_set_text(s_detail, text);
            break;
        case Page::kTools:
            lv_label_set_text(s_title, "宿舍工具与闹钟");
            lv_label_set_text(s_primary, state.open_dorm_items > 0 ? state.dorm_title : "宿舍事项已完成");
            std::snprintf(text, sizeof(text), "宿舍事项 %u  |  闹钟 %u", state.open_dorm_items,
                          state.alarm_count);
            lv_label_set_text(s_secondary, text);
            if (state.quick_alarm_enabled) {
                const time_t alarm_time = static_cast<time_t>(state.quick_alarm_epoch);
                std::tm alarm_local{};
                localtime_r(&alarm_time, &alarm_local);
                std::snprintf(text, sizeof(text), "快速闹钟 %02d:%02d，双击取消",
                              alarm_local.tm_hour, alarm_local.tm_min);
            } else {
                std::snprintf(text, sizeof(text), "双击创建1分钟快速闹钟");
            }
            lv_label_set_text(s_detail, text);
            break;
        case Page::kDaily:
            if (state.daily_view == 0) {
                lv_label_set_text(s_title, "每日金句");
                lv_label_set_text(s_primary, state.daily_quote);
                lv_label_set_text(s_secondary, state.daily_quote_source);
                lv_label_set_text(s_detail, state.daily_online
                                                ? "今日联网缓存  双击查看古诗文"
                                                : "离线缓存  联网后自动更新");
            } else if (state.daily_view == 1) {
                lv_label_set_text(s_title, state.daily_poem_title);
                lv_label_set_text(s_primary, state.daily_poem);
                lv_label_set_text(s_secondary, state.daily_poem_author);
                lv_label_set_text(s_detail, "高中古诗文  双击查看英语好句");
            } else {
                lv_label_set_text(s_title, "每日英语好句");
                lv_label_set_text(s_primary, state.daily_english);
                std::snprintf(text, sizeof(text), "— %s", state.daily_english_author);
                lv_label_set_text(s_secondary, text);
                lv_label_set_text(s_detail, state.daily_translation);
            }
            if (state.daily_refreshing) lv_label_set_text(s_secondary, "正在联网更新每日内容…");
            break;
        case Page::kReader:
            lv_label_set_text(s_title, state.reader_file[0] != '\0' ? state.reader_file : "本地资料阅读");
            lv_label_set_text(s_primary, state.reader_excerpt[0] != '\0' ? state.reader_excerpt : "未找到TXT/Markdown文档");
            std::snprintf(text, sizeof(text), "阅读位置 %lu 字节", static_cast<unsigned long>(state.reader_offset));
            lv_label_set_text(s_secondary, text);
            lv_label_set_text(s_detail, "文档放入SD卡 /assets/books，双击翻页");
            break;
        case Page::kSettings:
            lv_label_set_text(s_title, "设备设置");
            // Keep a compact now-playing readout above the device settings.
            if (settings_playback) {
                std::snprintf(text, sizeof(text), "%s %s  %u/%u 秒",
                              state.playback_state == 2 ? "已暂停" : "正在播放",
                              state.playback_name,
                              static_cast<unsigned>(state.playback_elapsed_seconds),
                              static_cast<unsigned>(state.playback_total_seconds));
            } else if (state.softap_enabled) {
                std::snprintf(text, sizeof(text), "热点 %s", state.softap_ssid);
            } else {
                std::snprintf(text, sizeof(text), "音量 %u%%  %s", state.volume_percent,
                              state.muted ? "静音" : "有声");
            }
            set_player_text(s_primary, text);
            if (state.softap_enabled) {
                std::snprintf(text, sizeof(text), "音量%u%% %s · 免打扰%s", state.volume_percent,
                              state.muted ? "静音" : "有声", state.do_not_disturb ? "开启" : "关闭");
            } else {
                std::snprintf(text, sizeof(text), "免打扰%s  BLE配对码 %06lu",
                              state.do_not_disturb ? "开启" : "关闭",
                              static_cast<unsigned long>(state.ble_passkey));
            }
            lv_label_set_text(s_secondary, text);
            std::snprintf(text, sizeof(text), "热点密码 %s\n同时用于升级签名", state.web_password);
            lv_label_set_text(s_detail, text);
            break;
        default:
            break;
    }
    if (state.alarm_ringing) {
        lv_label_set_text(s_alert_title, "闹钟提醒");
        lv_label_set_text(s_alert_help, "单击稍后提醒  长按关闭");
        lv_obj_remove_flag(s_alarm_overlay, LV_OBJ_FLAG_HIDDEN);
    } else if (state.reminder_ringing) {
        lv_label_set_text(s_alert_title, state.reminder_title);
        lv_label_set_text(s_alert_help, state.reminder_detail);
        lv_obj_remove_flag(s_alarm_overlay, LV_OBJ_FLAG_HIDDEN);
    } else if (state.focus_completion_pending) {
        lv_label_set_text(s_alert_title, state.focus_task_title[0] != '\0'
            ? state.focus_task_title : "这项任务完成了吗？");
        lv_label_set_text(s_alert_help, "任务完成了吗？\n双击完成 · 单击稍后");
        lv_obj_remove_flag(s_alarm_overlay, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_alarm_overlay, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_invalidate(lv_screen_active());
    UiPort_Unlock();
    return ESP_OK;
}

}  // namespace dormhub::ui
