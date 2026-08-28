#include "dormhub/platform.hpp"

#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_system.h"
#include "nvs_flash.h"

namespace dormhub {
namespace {

constexpr char kTag[] = "platform";

}  // namespace

esp_err_t initialize_platform() {
    const esp_err_t nvs_result = nvs_flash_init();
    if (nvs_result != ESP_OK) {
        // DormHub does not erase NVS automatically: alarms and settings are
        // important data. A future recovery module will offer explicit repair.
        ESP_LOGE(kTag, "NVS initialization failed: %s",
                 esp_err_to_name(nvs_result));
        return nvs_result;
    }

    esp_chip_info_t chip_info{};
    esp_chip_info(&chip_info);
    const esp_app_desc_t* app = esp_app_get_description();
    ESP_LOGI(kTag, "firmware=%s version=%s", app->project_name, app->version);
    ESP_LOGI(kTag, "cores=%u flash=%s reset_reason=%d",
             static_cast<unsigned>(chip_info.cores),
             (chip_info.features & CHIP_FEATURE_EMB_FLASH) != 0 ? "embedded"
                                                                : "external",
             static_cast<int>(esp_reset_reason()));
    return ESP_OK;
}

}  // namespace dormhub

