#pragma once
#include "esp_err.h"
#include "wear_levelling.h"
struct esp_vfs_fat_mount_config_t {
    bool format_if_mount_failed;
    int max_files;
    unsigned allocation_unit_size;
    bool disk_status_check_enable;
    bool use_one_fat;
};
inline int esp_vfs_fat_spiflash_mount_rw_wl(const char*, const char*, const esp_vfs_fat_mount_config_t*, wl_handle_t*) { return ESP_FAIL; }
