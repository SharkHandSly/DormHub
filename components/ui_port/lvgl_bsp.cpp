// Derived from Waveshare ESP32-S3-RLCD-4.2 09_LVGL_V9_Test.
// Modified for DormHub: owns the board display bridge and reports failures.
// SPDX-License-Identifier: Apache-2.0
#include "lvgl_bsp.h"

#include <assert.h>
#include <cstddef>
#include <cstdint>

#include "display_bsp.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl.h"

namespace {

constexpr char kTag[] = "ui_port";
constexpr int kWidth = 400;
constexpr int kHeight = 300;
constexpr int kTickPeriodMs = 5;
constexpr int kTaskMinDelayMs = 20;
constexpr int kTaskMaxDelayMs = 500;
constexpr size_t kBytesPerPixel = 2;

StaticSemaphore_t g_lvgl_mutex_storage{};
SemaphoreHandle_t g_lvgl_mutex = nullptr;
esp_timer_handle_t g_tick_timer = nullptr;
DisplayPort *g_display = nullptr;

void increase_lvgl_tick(void *arg) {
    (void)arg;
    lv_tick_inc(kTickPeriodMs);
}

void flush_display(lv_display_t *display, const lv_area_t *area,
                   uint8_t *color_map) {
    assert(g_display != nullptr);
    const auto *pixels = reinterpret_cast<const uint16_t *>(color_map);
    const size_t source_width = static_cast<size_t>(lv_area_get_width(area));
    const size_t source_height = static_cast<size_t>(lv_area_get_height(area));
    const bool converted = g_display->RLCD_WriteRgb565(
        area->x1, area->y1, area->x2, area->y2, pixels, source_width,
        source_width * source_height);
    ESP_ERROR_CHECK(converted ? ESP_OK : ESP_ERR_INVALID_ARG);
    g_display->RLCD_Display();
    lv_display_flush_ready(display);
}

void lvgl_task(void *arg) {
    (void)arg;
    while (true) {
        uint32_t delay_ms = kTaskMaxDelayMs;
        if (UiPort_Lock(-1)) {
            delay_ms = lv_timer_handler();
            UiPort_Unlock();
        }
        if (delay_ms > kTaskMaxDelayMs) {
            delay_ms = kTaskMaxDelayMs;
        } else if (delay_ms < kTaskMinDelayMs) {
            delay_ms = kTaskMinDelayMs;
        }
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
}

}  // namespace

bool UiPort_Lock(int timeout_ms) {
    if (g_lvgl_mutex == nullptr) {
        return false;
    }
    const TickType_t timeout = timeout_ms < 0 ? portMAX_DELAY
                                              : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTake(g_lvgl_mutex, timeout) == pdTRUE;
}

void UiPort_Unlock() {
    assert(g_lvgl_mutex != nullptr);
    xSemaphoreGive(g_lvgl_mutex);
}

esp_err_t UiPort_Init() {
    ESP_RETURN_ON_FALSE(g_display == nullptr, ESP_ERR_INVALID_STATE, kTag,
                        "UI port is already initialized");

    static DisplayPort display(12, 11, 5, 40, 41, kWidth, kHeight);
    g_display = &display;
    g_display->RLCD_Init();

    g_lvgl_mutex = xSemaphoreCreateMutexStatic(&g_lvgl_mutex_storage);
    ESP_RETURN_ON_FALSE(g_lvgl_mutex != nullptr, ESP_ERR_NO_MEM, kTag,
                        "Failed to create LVGL mutex");

    lv_init();
    lv_display_t *lv_display = lv_display_create(kWidth, kHeight);
    ESP_RETURN_ON_FALSE(lv_display != nullptr, ESP_ERR_NO_MEM, kTag,
                        "Failed to create LVGL display");
    lv_display_set_color_format(lv_display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(lv_display, flush_display);

    constexpr size_t kBufferSize = kWidth * kHeight * kBytesPerPixel;
    auto *buffer_1 = static_cast<uint8_t *>(
        heap_caps_malloc(kBufferSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    auto *buffer_2 = static_cast<uint8_t *>(
        heap_caps_malloc(kBufferSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    ESP_RETURN_ON_FALSE(buffer_1 != nullptr && buffer_2 != nullptr,
                        ESP_ERR_NO_MEM, kTag,
                        "Failed to allocate LVGL buffers in PSRAM");
    lv_display_set_buffers(lv_display, buffer_1, buffer_2, kBufferSize,
                           LV_DISPLAY_RENDER_MODE_FULL);

    esp_timer_create_args_t timer_args{};
    timer_args.callback = increase_lvgl_tick;
    timer_args.name = "lvgl_tick";
    ESP_RETURN_ON_ERROR(esp_timer_create(&timer_args, &g_tick_timer), kTag,
                        "Failed to create LVGL tick timer");
    ESP_RETURN_ON_ERROR(
        esp_timer_start_periodic(g_tick_timer, kTickPeriodMs * 1000), kTag,
        "Failed to start LVGL tick timer");

    const BaseType_t task_created = xTaskCreatePinnedToCore(
        lvgl_task, "lvgl", 6 * 1024, nullptr, 5, nullptr, 0);
    ESP_RETURN_ON_FALSE(task_created == pdPASS, ESP_ERR_NO_MEM, kTag,
                        "Failed to create LVGL task");
    ESP_LOGI(kTag, "LVGL 9.4.0 initialized at %dx%d", kWidth, kHeight);
    return ESP_OK;
}
