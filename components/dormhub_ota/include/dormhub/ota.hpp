#pragma once

#include "esp_err.h"

namespace dormhub::ota {

// Confirms a newly booted OTA image after all required services are healthy.
esp_err_t confirm_running_image();
// Applies /sdcard/update.bin using the inactive OTA slot and restarts on success.
esp_err_t apply_sd_update_if_present();

}  // namespace dormhub::ota
