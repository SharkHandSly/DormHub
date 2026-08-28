#include "dormhub/ui.hpp"

#include <cstdlib>
#include <cstdio>

#include "esp_check.h"
#include "esp_log.h"
#include "lvgl.h"
#include "lvgl_bsp.h"

extern "C" {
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

bool validate_homepage_fonts(const lv_font_t* font, const char* name) {
    constexpr uint32_t required_glyphs[]{
        '0', ':', '/', '%', 'C', 'B', '|', '-', '+',
        0x4e00,  // 一
        0x4e0b,  // 下
        0x4eca,  // 今
        0x529e,  // 办
        0x5206,  // 分
        0x5f85,  // 待
        0x65e5,  // 日
        0x8282,  // 节
        0x8bfe,  // 课
        0x9875,  // 页
        0x9996,  // 首
    };
    bool complete = true;
    for (const uint32_t codepoint : required_glyphs) {
        lv_font_glyph_dsc_t glyph{};
        if (!lv_font_get_glyph_dsc(font, &glyph, codepoint, 0)) {
            ESP_LOGE(kTag, "%s missing glyph U+%04lX", name,
                     static_cast<unsigned long>(codepoint));
            complete = false;
        }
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

void create_page() {
    lv_obj_t* screen = lv_screen_active();
    style_base(screen);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    s_clock = make_label(screen, 14, 9, &dormhub_zh_24);
    s_status = make_label(screen, 176, 14, &dormhub_zh_16);
    lv_obj_set_width(s_status, 210);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_RIGHT, 0);
    make_line(screen, 14, 43, 372, 2);
    s_page = make_label(screen, 14, 57, &dormhub_zh_16);
    s_title = make_label(screen, 14, 83, &dormhub_zh_24);
    lv_obj_set_width(s_title, 372);
    s_primary = make_label(screen, 14, 125, &dormhub_zh_24);
    lv_obj_set_width(s_primary, 372);
    s_secondary = make_label(screen, 14, 163, &dormhub_zh_16);
    lv_obj_set_width(s_secondary, 372);
    s_detail = make_label(screen, 14, 197, &dormhub_zh_16);
    lv_obj_set_width(s_detail, 372);
    make_line(screen, 14, 249, 372, 2);
    s_footer = make_label(screen, 14, 264, &dormhub_zh_16);
    lv_label_set_text(s_footer, "单击切页  双击操作  长按返回/停止");

    s_alarm_overlay = lv_obj_create(screen);
    style_base(s_alarm_overlay);
    lv_obj_set_pos(s_alarm_overlay, 28, 70);
    lv_obj_set_size(s_alarm_overlay, 344, 160);
    lv_obj_set_style_border_color(s_alarm_overlay, kBlack, 0);
    lv_obj_set_style_border_width(s_alarm_overlay, 5, 0);
    lv_obj_t* alarm = make_label(s_alarm_overlay, 110, 29, &dormhub_zh_24);
    lv_label_set_text(alarm, "闹钟提醒");
    lv_obj_t* help = make_label(s_alarm_overlay, 108, 83, &dormhub_zh_16);
    lv_label_set_text(help, "双击关闭");
    lv_obj_add_flag(s_alarm_overlay, LV_OBJ_FLAG_HIDDEN);
}

const char* page_name(Page page) {
    constexpr const char* names[]{"首页", "课表", "任务", "闹钟", "番茄钟"};
    const unsigned index = static_cast<unsigned>(page);
    return index < static_cast<unsigned>(Page::kCount) ? names[index] : "首页";
}

const char* focus_name(uint8_t status) {
    constexpr const char* names[]{"准备开始", "专注中", "已暂停", "休息中"};
    return status < 4 ? names[status] : "准备开始";
}

}  // namespace

esp_err_t initialize() {
    ESP_RETURN_ON_ERROR(UiPort_Init(), kTag, "Display/UI port init failed");
    ESP_RETURN_ON_FALSE(validate_homepage_fonts(&dormhub_zh_16, "dormhub_zh_16") &&
                            validate_homepage_fonts(&dormhub_zh_24, "dormhub_zh_24"),
                        ESP_ERR_NOT_FOUND, kTag, "UI font validation failed");
    ESP_RETURN_ON_FALSE(UiPort_Lock(1000), ESP_ERR_TIMEOUT, kTag,
                        "Timed out waiting for LVGL lock");
    create_page();
    UiPort_Unlock();
    ESP_LOGI(kTag, "DormHub Phase 1 interface created");
    return ESP_OK;
}

esp_err_t update(const DashboardState& state) {
    ESP_RETURN_ON_FALSE(s_clock != nullptr, ESP_ERR_INVALID_STATE, kTag,
                        "UI is not initialized");
    ESP_RETURN_ON_FALSE(UiPort_Lock(1000), ESP_ERR_TIMEOUT, kTag,
                        "Timed out waiting for LVGL lock");
    char text[160]{};
    if (state.time_valid) {
        std::snprintf(text, sizeof(text), "%02d:%02d  %02d/%02d",
                      state.local_time.tm_hour, state.local_time.tm_min,
                      state.local_time.tm_mon + 1, state.local_time.tm_mday);
    } else {
        std::snprintf(text, sizeof(text), "--:--  时钟异常");
    }
    lv_label_set_text(s_clock, text);
    if (state.environment_valid && state.battery_valid) {
        std::snprintf(text, sizeof(text), "%ld.%02ldC %lu%% 电%u%% 卡%s",
                      static_cast<long>(state.temperature_centi_c / 100),
                      static_cast<long>(std::abs(state.temperature_centi_c % 100)),
                      static_cast<unsigned long>(state.humidity_centi_percent / 100),
                      state.battery_percent, state.sd_online ? "有" : "无");
    } else {
        std::snprintf(text, sizeof(text), "环境-- 电量%s 卡%s",
                      state.battery_valid ? "正常" : "--", state.sd_online ? "有" : "无");
    }
    lv_label_set_text(s_status, text);
    std::snprintf(text, sizeof(text), "%s  /  第 %d 周", page_name(state.page),
                  state.semester_week);
    lv_label_set_text(s_page, text);

    switch (state.page) {
        case Page::kHome:
            lv_label_set_text(s_title, "下一节课");
            lv_label_set_text(s_primary, state.course_valid ? state.course_name : "暂无课程");
            if (state.course_valid) {
                std::snprintf(text, sizeof(text), "%02u:%02u  地点 %s",
                              state.course_start_minute / 60,
                              state.course_start_minute % 60, state.course_room);
            } else {
                std::snprintf(text, sizeof(text), "当前课表空闲");
            }
            lv_label_set_text(s_secondary, text);
            std::snprintf(text, sizeof(text), "待办 %u 项  |  今日专注 %lu 分钟",
                          state.open_tasks,
                          static_cast<unsigned long>(state.focus_today_seconds / 60));
            lv_label_set_text(s_detail, text);
            break;
        case Page::kTimetable:
            std::snprintf(text, sizeof(text), "课程 %u / %u",
                          state.schedule_count == 0 ? 0 : state.schedule_position + 1,
                          state.schedule_count);
            lv_label_set_text(s_title, text);
            lv_label_set_text(s_primary, state.schedule_count > 0 ? state.schedule_name : "暂无课程");
            if (state.schedule_count > 0) {
                constexpr const char* days[]{"周日", "周一", "周二", "周三", "周四", "周五", "周六"};
                const char* day = state.schedule_weekday < 7 ? days[state.schedule_weekday] : "---";
                std::snprintf(text, sizeof(text), "%s %02u:%02u  教室 %s", day,
                              state.schedule_start_minute / 60,
                              state.schedule_start_minute % 60, state.schedule_room);
            } else {
                std::snprintf(text, sizeof(text), "离线课表已就绪");
            }
            lv_label_set_text(s_secondary, text);
            lv_label_set_text(s_detail, "双击浏览全部课程");
            break;
        case Page::kTasks:
            lv_label_set_text(s_title, "下一项任务");
            lv_label_set_text(s_primary, state.open_tasks > 0 ? state.task_title : "全部任务已完成");
            std::snprintf(text, sizeof(text), "剩余 %u 项", state.open_tasks);
            lv_label_set_text(s_secondary, text);
            lv_label_set_text(s_detail, "双击切换任务状态");
            break;
        case Page::kAlarm: {
            lv_label_set_text(s_title, "快速闹钟");
            if (state.quick_alarm_enabled) {
                const time_t alarm_time = static_cast<time_t>(state.quick_alarm_epoch);
                std::tm alarm_local{};
                localtime_r(&alarm_time, &alarm_local);
                std::snprintf(text, sizeof(text), "%02d:%02d", alarm_local.tm_hour,
                              alarm_local.tm_min);
                lv_label_set_text(s_primary, text);
                lv_label_set_text(s_secondary, "已启用");
            } else {
                lv_label_set_text(s_primary, "+ 1 分钟");
                lv_label_set_text(s_secondary, "未启用");
            }
            lv_label_set_text(s_detail, "双击创建或取消");
            break;
        }
        case Page::kFocus:
            lv_label_set_text(s_title, focus_name(state.focus_status));
            std::snprintf(text, sizeof(text), "%02lu:%02lu",
                          static_cast<unsigned long>(state.focus_remaining_seconds / 60),
                          static_cast<unsigned long>(state.focus_remaining_seconds % 60));
            lv_label_set_text(s_primary, text);
            std::snprintf(text, sizeof(text), "完成 %u 轮  |  今日 %lu 分钟", state.focus_cycles,
                          static_cast<unsigned long>(state.focus_today_seconds / 60));
            lv_label_set_text(s_secondary, text);
            lv_label_set_text(s_detail, "双击开始/暂停  |  长按停止");
            break;
        default:
            break;
    }
    if (state.alarm_ringing) lv_obj_remove_flag(s_alarm_overlay, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_alarm_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_invalidate(lv_screen_active());
    UiPort_Unlock();
    return ESP_OK;
}

}  // namespace dormhub::ui
