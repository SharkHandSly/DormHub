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
    lv_deinit();
}
