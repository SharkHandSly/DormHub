#include "dormhub/ota.hpp"

#include <cstdio>

#include "dormhub/board.hpp"
#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"

namespace dormhub::ota {
namespace { constexpr char kTag[] = "ota"; }

esp_err_t confirm_running_image() {
    const esp_partition_t* running = esp_ota_get_running_partition();
    esp_ota_img_states_t state{};
    const esp_err_t result = esp_ota_get_state_partition(running, &state);
    if (result == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGI(kTag, "firmware self-test passed; confirming OTA image");
        return esp_ota_mark_app_valid_cancel_rollback();
    }
    return result == ESP_ERR_NOT_SUPPORTED ? ESP_OK : result;
}

esp_err_t apply_sd_update_if_present() {
    if (!board::sd_mounted()) return ESP_ERR_NOT_FOUND;
    ESP_RETURN_ON_ERROR(board::sd_lock(3000), kTag, "SD lock failed");
    FILE* file = std::fopen("/sdcard/update.bin", "rb");
    if (file == nullptr) { board::sd_unlock(); return ESP_ERR_NOT_FOUND; }
    const esp_partition_t* target = esp_ota_get_next_update_partition(nullptr);
    if (target == nullptr) { std::fclose(file); board::sd_unlock(); return ESP_ERR_NOT_FOUND; }
    esp_ota_handle_t handle = 0;
    esp_err_t result = esp_ota_begin(target, OTA_SIZE_UNKNOWN, &handle);
    uint8_t buffer[4096];
    size_t total = 0;
    while (result == ESP_OK) {
        const size_t read = std::fread(buffer, 1, sizeof(buffer), file);
        if (read == 0) {
            if (std::ferror(file) != 0) result = ESP_FAIL;
            break;
        }
        result = esp_ota_write(handle, buffer, read);
        total += read;
    }
    std::fclose(file);
    if (result == ESP_OK) result = esp_ota_end(handle);
    else (void)esp_ota_abort(handle);
    if (result == ESP_OK) result = esp_ota_set_boot_partition(target);
    if (result == ESP_OK) {
        (void)rename("/sdcard/update.bin", "/sdcard/update.applied.bin");
        ESP_LOGI(kTag, "SD firmware update accepted (%u bytes); restarting",
                 static_cast<unsigned>(total));
    }
    board::sd_unlock();
    if (result == ESP_OK) esp_restart();
    return result;
}

}  // namespace dormhub::ota
