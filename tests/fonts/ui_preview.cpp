#include "dormhub/ui.hpp"
#include "lvgl.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

extern "C" { LV_FONT_DECLARE(dormhub_zh_24); }
static lv_obj_t *find_label(lv_obj_t *parent, const char *text) {
    if (lv_obj_check_type(parent, &lv_label_class) &&
        std::strcmp(lv_label_get_text(parent), text) == 0) return parent;
    for (uint32_t i = 0; i < lv_obj_get_child_count(parent); ++i) {
        if (auto *found = find_label(lv_obj_get_child(parent, i), text)) return found;
    }
    return nullptr;
}
static void check_title(const char *text) {
    lv_obj_t *label = find_label(lv_screen_active(), text);
    assert(label);
    assert(lv_obj_get_style_text_font(label, LV_PART_MAIN) == &dormhub_zh_24);
}

static bool visible(lv_obj_t *object) {
    for (; object; object = lv_obj_get_parent(object)) {
        if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN)) return false;
    }
    return true;
}
static lv_obj_t *find_visible_label(lv_obj_t *parent, const char *text) {
    if (!visible(parent)) return nullptr;
    if (lv_obj_check_type(parent, &lv_label_class) &&
        std::strcmp(lv_label_get_text(parent), text) == 0) return parent;
    for (uint32_t i = 0; i < lv_obj_get_child_count(parent); ++i) {
        if (auto *found = find_visible_label(lv_obj_get_child(parent, i), text)) return found;
    }
    return nullptr;
}
static lv_obj_t *require_visible(const char *text) {
    auto *label = find_visible_label(lv_screen_active(), text);
    assert(label);
    return label;
}
static void check_visible_bounds(lv_obj_t *parent) {
    if (!visible(parent)) return;
    lv_area_t area{};
    lv_obj_get_coords(parent, &area);
    assert(area.x1 >= 0 && area.y1 >= 0 && area.x2 < 400 && area.y2 < 300);
    for (uint32_t i = 0; i < lv_obj_get_child_count(parent); ++i)
        check_visible_bounds(lv_obj_get_child(parent, i));
}
static lv_obj_t *find_table(lv_obj_t *parent) {
    if (lv_obj_check_type(parent, &lv_table_class)) return parent;
    for (uint32_t i = 0; i < lv_obj_get_child_count(parent); ++i) {
        if (auto *found = find_table(lv_obj_get_child(parent, i))) return found;
    }
    return nullptr;
}

static unsigned char framebuffer[400 * 300 * 3];
static unsigned char render_buffer[sizeof(framebuffer)];
static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels) {
    const int width = area->x2 - area->x1 + 1;
    for (int y = area->y1; y <= area->y2; ++y) {
        std::memcpy(framebuffer + (y * 400 + area->x1) * 3, pixels, width * 3);
        pixels += width * 3;
    }
    lv_display_flush_ready(display);
}
static void save(const std::string &path) {
    lv_refr_now(nullptr);
    FILE *f = std::fopen(path.c_str(), "wb");
    assert(f);
    std::fprintf(f, "P6\n400 300\n255\n");
    assert(std::fwrite(framebuffer, 1, sizeof(framebuffer), f) == sizeof(framebuffer));
    std::fclose(f);
}
static void check_selected(const char *text, bool selected = true) {
    auto *label = require_visible(text);
    auto *button = lv_obj_get_parent(label);
    lv_area_t area{};
    lv_obj_get_coords(button, &area);
    assert(framebuffer[((area.y1 + 3) * 400 + area.x1 + 3) * 3] == (selected ? 0 : 255));
    assert(lv_color_eq(lv_obj_get_style_text_color(label, LV_PART_MAIN),
                       selected ? lv_color_white() : lv_color_black()));
}
static void save_music(const dormhub::ui::DashboardState &state,
                       const std::string &directory, const char *name) {
    assert(dormhub::ui::update(state) == ESP_OK);
    save(directory + "/" + name + ".ppm");
    check_visible_bounds(lv_screen_active());
    require_visible("单击选择  双击执行  长按概览");
    assert(!find_visible_label(lv_screen_active(), "单击切页  双击操作  长按语音"));
}
static void check_scroll_survives_updates(const dormhub::ui::DashboardState &state,
                                          const char *name, bool advance_playback = false) {
    auto *label = require_visible(name);
    lv_area_t area{};
    lv_obj_get_coords(label, &area);
    const int width = lv_area_get_width(&area);
    const int height = lv_area_get_height(&area);
    std::string initial;
    for (int y = area.y1; y <= area.y2; ++y)
        initial.append(reinterpret_cast<char *>(framebuffer + (y * 400 + area.x1) * 3), width * 3);
    auto next = state;
    for (unsigned tick = 0; tick < 3; ++tick) {
        lv_tick_inc(1000);
        lv_timer_handler();
        if (advance_playback) ++next.playback_elapsed_seconds;
        assert(dormhub::ui::update(next) == ESP_OK);
        lv_refr_now(nullptr);
    }
    bool changed = false;
    for (int y = 0; y < height; ++y) {
        if (std::memcmp(initial.data() + y * width * 3,
                        framebuffer + ((area.y1 + y) * 400 + area.x1) * 3, width * 3) != 0)
            changed = true;
    }
    // The scrolled pixels move even while the dashboard is republished at 1 Hz.
    assert(changed);
}
int main(int argc, char **argv) {
    assert(argc == 2);
    lv_init();
    lv_display_t *display = lv_display_create(400, 300);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB888);
    lv_display_set_buffers(display, render_buffer, nullptr, sizeof(render_buffer), LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(display, flush);
    assert(dormhub::ui::initialize() == ESP_OK);
    dormhub::ui::DashboardState s{};
    s.time_valid = true;
    s.local_time.tm_hour = 12;
    s.local_time.tm_min = 34;
    s.local_time.tm_mon = 8;
    s.local_time.tm_mday = 8;
    s.local_time.tm_wday = 2;
    s.semester_week = 2;
    s.environment_valid = s.battery_valid = true;
    s.temperature_centi_c = 2650;
    s.humidity_centi_percent = 5500;
    s.battery_percent = 90;
    s.page = dormhub::ui::Page::kDaily;
    s.daily_view = 1;
    std::snprintf(s.daily_poem_title, sizeof(s.daily_poem_title), "㐀：中文标题“字号一致”");
    std::snprintf(s.daily_poem, sizeof(s.daily_poem), "学而时习之，不亦说乎？\n“中文标点”——省略号…");
    assert(dormhub::ui::update(s) == ESP_OK);
    check_title(s.daily_poem_title);
    save(std::string(argv[1]) + "/ui-title.ppm");
    s.page = dormhub::ui::Page::kEnvironment;
    assert(dormhub::ui::update(s) == ESP_OK);
    check_title("温湿度与舒适度");
    save(std::string(argv[1]) + "/ui-symbols.ppm");
    s.reminder_ringing = true;
    std::snprintf(s.reminder_title, sizeof(s.reminder_title), "㐀：课程提醒");
    std::snprintf(s.reminder_detail, sizeof(s.reminder_detail), "12:34 开始，单击关闭");
    assert(dormhub::ui::update(s) == ESP_OK);
    check_title(s.reminder_title);
    save(std::string(argv[1]) + "/ui-alert.ppm");
    s.reminder_ringing = false;
    s.page = dormhub::ui::Page::kTimetable;
    s.schedule_overview_mode = true;
    for (auto &row : s.schedule_subjects) for (auto &subject : row)
        std::snprintf(subject, sizeof(subject), "语文");
    assert(dormhub::ui::update(s) == ESP_OK);
    save(std::string(argv[1]) + "/ui-timetable.ppm");
    s.course_is_current = s.course_valid = s.schedule_current_valid = true;
    s.course_countdown_minutes = 18;
    s.local_time.tm_hour = 7;
    s.local_time.tm_min = 42;
    s.local_time.tm_mday = 7;
    s.local_time.tm_wday = 1;
    s.course_start_minute = 440;
    s.course_end_minute = 480;
    s.schedule_current_row = 1;
    s.schedule_current_day = 0;
    std::snprintf(s.course_name, sizeof(s.course_name), "当前语文课");
    assert(dormhub::ui::update(s) == ESP_OK);
    save(std::string(argv[1]) + "/ui-timetable-current.ppm");
    lv_obj_t *table = find_table(lv_screen_active());
    assert(table);
    lv_obj_update_layout(table);
    const int cell_x = lv_obj_get_x(table) + 62 + 43 + 3;
    const int cell_y = lv_obj_get_y(table) + 16 * 2 + 3;
    // The active cell fills black while an adjacent inactive cell stays white.
    assert(framebuffer[(cell_y * 400 + cell_x) * 3] == 0);
    const int day_width = (400 - 62 - 43) / dormhub::ui::kTimetableDays;
    assert(framebuffer[(cell_y * 400 + cell_x + day_width) * 3] == 255);
    s.page = dormhub::ui::Page::kHome;
    assert(dormhub::ui::update(s) == ESP_OK);
    check_title("正在上课");
    save(std::string(argv[1]) + "/ui-current-course.ppm");
    s.course_is_current = s.course_valid = false;
    s.local_time.tm_hour = 22;
    s.tomorrow_course_count = 4;
    s.tomorrow_course_start_minute = 490;
    std::snprintf(s.tomorrow_course_name, sizeof(s.tomorrow_course_name), "明日数学");
    assert(dormhub::ui::update(s) == ESP_OK);
    check_title("明日课程");
    save(std::string(argv[1]) + "/ui-tomorrow.ppm");
    s.focus_completion_pending = true;
    std::snprintf(s.focus_task_title, sizeof(s.focus_task_title), "数学作业完成了吗");
    assert(dormhub::ui::update(s) == ESP_OK);
    check_title(s.focus_task_title);
    save(std::string(argv[1]) + "/ui-focus-confirm.ppm");
    // Exercise the device player with real font rendering and visible bounds.
    // These fixtures are sample data, independent of the application playlist.
    s.focus_completion_pending = false;
    s.page = dormhub::ui::Page::kMusic;
    s.playback_available = s.playback_sd_online = true;
    s.playback_track_count = 28;
    s.playback_track_index = 2;
    s.playback_state = 1;
    s.playback_elapsed_seconds = 83;
    s.playback_total_seconds = 246;
    s.volume_percent = 65;
    s.playback_mode = 2;
    s.player_control = static_cast<uint8_t>(dormhub::ui::PlayerControl::kPlayPause);
    std::snprintf(s.playback_name, sizeof(s.playback_name), "晴天 - 周杰伦.mp3");
    save_music(s, argv[1], "ui-player-playing");
    require_visible("正在播放  MP3  3 / 28");
    require_visible("01:23");
    require_visible("时长 04:06");
    require_visible("列表循环");
    check_selected("暂停");
    check_selected("上一首", false);
    assert(framebuffer[(137 * 400 + 20) * 3] == 0);
    assert(framebuffer[(137 * 400 + 384) * 3] == 255);
    constexpr const char *control_texts[]{
        "暂停", "上一首", "下一首", "-10秒", "+10秒", "音量-", "音量+", "静音",
        "模式", "曲库", "停止", "概览",
    };
    for (unsigned control = 0; control < static_cast<unsigned>(dormhub::ui::PlayerControl::kCount); ++control) {
        s.player_control = static_cast<uint8_t>(control);
        assert(dormhub::ui::update(s) == ESP_OK);
        lv_refr_now(nullptr);
        check_visible_bounds(lv_screen_active());
        check_selected(control_texts[control]);
    }

    s.playback_state = 2;
    s.muted = true;
    s.playback_mode = 1;
    s.player_control = static_cast<uint8_t>(dormhub::ui::PlayerControl::kMute);
    constexpr char long_track_name[] =
        "㐀：雨夜学习时听的钢琴音乐专辑第十一乐章现场录音完整版温柔旋律与长中文名称完整保存验证.wav";
    static_assert(sizeof(long_track_name) > 96 && sizeof(long_track_name) <= sizeof(s.playback_name));
    assert(std::snprintf(s.playback_name, sizeof(s.playback_name), "%s", long_track_name) ==
           static_cast<int>(sizeof(long_track_name) - 1));
    save_music(s, argv[1], "ui-player-paused-long");
    auto *long_name = require_visible(long_track_name);
    assert(std::strcmp(s.playback_name, long_track_name) == 0);
    assert(lv_obj_get_width(long_name) == 372);
    assert(lv_label_get_long_mode(long_name) == LV_LABEL_LONG_SCROLL_CIRCULAR);
    assert(lv_obj_get_style_text_font(long_name, LV_PART_MAIN) == &dormhub_zh_24);
    require_visible("已暂停  WAV  3 / 28");
    require_visible("音量65%  静音");
    check_selected("取消静音");
    check_scroll_survives_updates(s, s.playback_name);
    auto settings = s;
    settings.page = dormhub::ui::Page::kSettings;
    settings.playback_state = 1;
    assert(dormhub::ui::update(settings) == ESP_OK);
    save(std::string(argv[1]) + "/ui-settings-player-long.ppm");
    char settings_readout[sizeof(settings.playback_name) + 64]{};
    std::snprintf(settings_readout, sizeof(settings_readout), "正在播放 %s  %u/%u 秒",
                  long_track_name, static_cast<unsigned>(settings.playback_elapsed_seconds),
                  static_cast<unsigned>(settings.playback_total_seconds));
    auto *settings_primary = require_visible(settings_readout);
    assert(lv_obj_get_width(settings_primary) == 372 && lv_obj_get_height(settings_primary) == 28);
    assert(lv_label_get_long_mode(settings_primary) == LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_area_t primary_area{}, secondary_area{};
    lv_obj_get_coords(settings_primary, &primary_area);
    lv_obj_get_coords(require_visible("免打扰关闭  BLE配对码 000000"), &secondary_area);
    assert(primary_area.y2 < secondary_area.y1);
    check_visible_bounds(lv_screen_active());
    check_scroll_survives_updates(settings, settings_readout, true);
    assert(std::strstr(lv_label_get_text(settings_primary), long_track_name));
    save(std::string(argv[1]) + "/ui-settings-player-long-scrolled.ppm");

    s.playback_loading = true;
    s.playback_total_seconds = 0;
    s.player_control = static_cast<uint8_t>(dormhub::ui::PlayerControl::kStop);
    save_music(s, argv[1], "ui-player-loading-unknown");
    require_visible("正在载入  WAV  3 / 28");
    require_visible("时长 未知");
    require_visible("正在读取音频，请稍候");
    check_selected("停止");
    assert(framebuffer[(137 * 400 + 20) * 3] == 255);

    s.playback_loading = false;
    s.playback_state = 0;
    s.playback_elapsed_seconds = s.playback_total_seconds = 3601;
    s.playback_mode = 0;
    save_music(s, argv[1], "ui-player-ended");
    require_visible("1:00:01");
    require_visible("时长 1:00:01");
    assert(framebuffer[(137 * 400 + 20) * 3] == 0);
    assert(framebuffer[(137 * 400 + 384) * 3] == 0);
    // An elapsed value beyond the total never overflows the progress frame.
    s.playback_elapsed_seconds = 0xffffffffU;
    save_music(s, argv[1], "ui-player-progress-clamped");
    assert(framebuffer[(137 * 400 + 385) * 3] == 0);
    assert(framebuffer[(137 * 400 + 386) * 3] == 255);

    s.playback_error[0] = '\0';
    s.playback_track_count = 0;
    s.playback_track_index = 0xffff;
    s.playback_name[0] = '\0';
    s.playback_elapsed_seconds = s.playback_total_seconds = 0;
    s.player_control = static_cast<uint8_t>(dormhub::ui::PlayerControl::kLibrary);
    save_music(s, argv[1], "ui-player-empty");
    require_visible("曲库为空");
    require_visible("将 MP3 / WAV 放入 /assets/audio，再刷新曲库");
    check_selected("曲库");
    s.playback_sd_online = false;
    save_music(s, argv[1], "ui-player-no-sd");
    require_visible("未检测到SD卡");
    require_visible("插入SD卡后，在曲库中刷新");
    s.playback_available = false;
    save_music(s, argv[1], "ui-player-unavailable");
    require_visible("音频暂不可用，请检查设备");
    s.playback_available = s.playback_sd_online = true;
    std::snprintf(s.playback_error, sizeof(s.playback_error), "音频文件损坏，请选择其他曲目");
    save_music(s, argv[1], "ui-player-error");
    require_visible(s.playback_error);

    s.playback_error[0] = '\0';
    s.player_library_view = true;
    s.playback_track_count = 12;
    s.player_library_top = 4;
    s.player_library_cursor = 5;
    std::snprintf(s.player_library_names[0], sizeof(s.player_library_names[0]), "钢琴曲练习 - 第一乐章.wav");
    constexpr char long_library_name[] =
        "㐀：非常长的中文音频名称在曲库中仍需完整保存并按选择滚动显示第二十二乐章现场录音完整版.mp3";
    static_assert(sizeof(long_library_name) > 96 && sizeof(long_library_name) <= sizeof(s.player_library_names[1]));
    assert(std::snprintf(s.player_library_names[1], sizeof(s.player_library_names[1]), "%s", long_library_name) ==
           static_cast<int>(sizeof(long_library_name) - 1));
    std::snprintf(s.player_library_names[2], sizeof(s.player_library_names[2]), "English listening unit 03.mp3");
    std::snprintf(s.player_library_names[3], sizeof(s.player_library_names[3]), "晚间轻音乐.wav");
    save_music(s, argv[1], "ui-player-library");
    require_visible("本地曲库");
    require_visible("005");
    require_visible(long_library_name);
    assert(std::strcmp(s.player_library_names[1], long_library_name) == 0);
    check_selected(s.player_library_names[1]);
    check_selected(s.player_library_names[0], false);
    assert(lv_label_get_long_mode(require_visible(s.player_library_names[1])) == LV_LABEL_LONG_SCROLL_CIRCULAR);
    assert(lv_label_get_long_mode(require_visible(s.player_library_names[0])) == LV_LABEL_LONG_CLIP);
    check_scroll_survives_updates(s, s.player_library_names[1]);
    s.player_library_cursor = s.playback_track_count;
    save_music(s, argv[1], "ui-player-library-refresh");
    check_selected("刷新曲库");
    s.player_library_cursor = s.playback_track_count + 1;
    save_music(s, argv[1], "ui-player-library-back");
    check_selected("返回播放");
    s.playback_track_count = 0;
    s.player_library_top = 0;
    s.player_library_cursor = 0;
    save_music(s, argv[1], "ui-player-library-empty");
    require_visible("曲库为空");
    require_visible("将 MP3 / WAV 存入SD卡 /assets/audio\n然后选择下方的刷新曲库");
    require_visible("双击刷新可重新扫描SD卡");
    check_selected("刷新曲库");
    s.playback_sd_online = false;
    s.player_library_cursor = 1;
    save_music(s, argv[1], "ui-player-library-no-sd");
    require_visible("未检测到SD卡");
    require_visible("插入SD卡后双击刷新");
    check_selected("返回播放");
    // Existing alerts stay above the new player.
    s.reminder_ringing = true;
    save_music(s, argv[1], "ui-player-reminder");
    require_visible(s.reminder_title);
    s.reminder_ringing = false;
    // Returning to the previous home restores its existing readout/footer.
    s.page = dormhub::ui::Page::kHome;
    assert(dormhub::ui::update(s) == ESP_OK);
    save(std::string(argv[1]) + "/ui-home-after-player.ppm");
    require_visible("明日课程");
    assert(lv_label_get_long_mode(require_visible("明日数学")) == LV_LABEL_LONG_WRAP);
    require_visible("单击切页  双击音乐  长按语音");
    lv_deinit();
}
