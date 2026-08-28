#include "dormhub/ui.hpp"

#include "esp_check.h"
#include "esp_log.h"
#include "lvgl.h"
#include "lvgl_bsp.h"

namespace dormhub::ui {
namespace {

constexpr char kTag[] = "ui";
constexpr lv_color_t kBlack = LV_COLOR_MAKE(0, 0, 0);
constexpr lv_color_t kWhite = LV_COLOR_MAKE(255, 255, 255);

void style_base(lv_obj_t *object) {
    lv_obj_remove_style_all(object);
    lv_obj_set_style_bg_color(object, kWhite, 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(object, kBlack, 0);
}

lv_obj_t *make_label(lv_obj_t *parent, const char *text, int x, int y,
                     const lv_font_t *font) {
    lv_obj_t *label = lv_label_create(parent);
    style_base(label);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_pos(label, x, y);
    return label;
}

void make_status_card(lv_obj_t *parent, int x, int y, const char *title,
                      const char *status, bool online) {
    lv_obj_t *card = lv_obj_create(parent);
    style_base(card);
    lv_obj_set_pos(card, x, y);
    lv_obj_set_size(card, 176, 48);
    lv_obj_set_style_border_color(card, kBlack, 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_radius(card, 0, 0);

    make_label(card, title, 10, 6, &lv_font_montserrat_14);
    lv_obj_t *status_label =
        make_label(card, status, 10, 25, &lv_font_montserrat_14);
    if (online) {
        lv_obj_set_style_text_decor(status_label, LV_TEXT_DECOR_UNDERLINE, 0);
    }

    lv_obj_t *marker = lv_obj_create(card);
    style_base(marker);
    lv_obj_set_pos(marker, 148, 14);
    lv_obj_set_size(marker, 12, 12);
    lv_obj_set_style_border_color(marker, kBlack, 0);
    lv_obj_set_style_border_width(marker, 2, 0);
    if (online) {
        lv_obj_set_style_bg_color(marker, kBlack, 0);
    }
}

void create_startup_page() {
    lv_obj_t *screen = lv_screen_active();
    style_base(screen);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    make_label(screen, "DORMHUB", 16, 12, &lv_font_montserrat_24);

    lv_obj_t *phase_badge = lv_obj_create(screen);
    style_base(phase_badge);
    lv_obj_set_pos(phase_badge, 282, 10);
    lv_obj_set_size(phase_badge, 102, 32);
    lv_obj_set_style_bg_color(phase_badge, kBlack, 0);
    lv_obj_t *phase = lv_label_create(phase_badge);
    lv_label_set_text(phase, "PHASE 0B");
    lv_obj_set_style_text_color(phase, kWhite, 0);
    lv_obj_set_style_text_font(phase, &lv_font_montserrat_14, 0);
    lv_obj_center(phase);

    lv_obj_t *divider = lv_obj_create(screen);
    style_base(divider);
    lv_obj_set_pos(divider, 16, 54);
    lv_obj_set_size(divider, 368, 2);
    lv_obj_set_style_bg_color(divider, kBlack, 0);

    make_label(screen, "SYSTEM STARTUP", 16, 68, &lv_font_montserrat_14);
    make_label(screen, "DISPLAY FOUNDATION", 16, 89,
               &lv_font_montserrat_24);
    make_label(screen, "Offline hardware bring-up diagnostic", 16, 121,
               &lv_font_montserrat_14);

    make_status_card(screen, 16, 151, "DISPLAY", "ONLINE", true);
    make_status_card(screen, 208, 151, "EVENT BUS", "ONLINE", true);
    make_status_card(screen, 16, 207, "RTC + SENSOR", "NEXT", false);
    make_status_card(screen, 208, 207, "SD + BATTERY", "NEXT", false);

    make_label(screen, "OFFLINE-FIRST  /  400 x 300  /  LVGL 9.4.0", 16,
               275, &lv_font_montserrat_14);
    lv_obj_invalidate(screen);
}

}  // namespace

esp_err_t initialize() {
    ESP_RETURN_ON_ERROR(UiPort_Init(), kTag, "Display/UI port init failed");
    ESP_RETURN_ON_FALSE(UiPort_Lock(1000), ESP_ERR_TIMEOUT, kTag,
                        "Timed out waiting for LVGL lock");
    create_startup_page();
    UiPort_Unlock();
    ESP_LOGI(kTag, "DormHub startup diagnostic page created");
    return ESP_OK;
}

}  // namespace dormhub::ui
