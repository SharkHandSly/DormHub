#include <cinttypes>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "dormhub/event.hpp"
#include "dormhub/event_bus.hpp"
#include "dormhub/platform.hpp"
#include "dormhub/ui.hpp"

namespace {

constexpr char kTag[] = "dormhub";

void log_event(const dormhub::Event& event) {
    ESP_LOGI(kTag, "event type=%u source=%u timestamp_us=%" PRIu64,
             static_cast<unsigned>(event.type),
             static_cast<unsigned>(event.source), event.timestamp_us);
}

}  // namespace

extern "C" void app_main(void) {
    ESP_LOGI(kTag, "DormHub booting");

    auto& event_bus = dormhub::EventBus::instance();
    ESP_ERROR_CHECK(event_bus.initialize());
    ESP_ERROR_CHECK(dormhub::initialize_platform());
    ESP_ERROR_CHECK(dormhub::ui::initialize());

    dormhub::Event ready{};
    ready.type = dormhub::EventType::kSystemReady;
    ready.source = dormhub::EventSource::kSystem;
    ready.timestamp_us = static_cast<uint64_t>(esp_timer_get_time());
    ESP_ERROR_CHECK(event_bus.publish(ready, 0));

    while (true) {
        dormhub::Event event{};
        if (event_bus.receive(event, pdMS_TO_TICKS(1000)) == ESP_OK) {
            log_event(event);
        }
    }
}
