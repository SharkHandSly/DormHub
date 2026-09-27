#pragma once
#include <cstring>
#include <vector>
#include "esp_err.h"
using nvs_handle_t = int;
constexpr int NVS_READWRITE = 1;
constexpr int NVS_READONLY = 0;
inline std::vector<unsigned char> test_nvs_blob;
inline int nvs_open(const char*, int, nvs_handle_t*) { return ESP_OK; }
inline int nvs_get_blob(nvs_handle_t, const char* key, void* output, size_t* size) {
    if (std::strcmp(key, "state_v3") || test_nvs_blob.size() != *size) return ESP_ERR_NOT_FOUND;
    std::memcpy(output, test_nvs_blob.data(), *size);
    return ESP_OK;
}
inline int nvs_erase_key(nvs_handle_t, const char*) { test_nvs_blob.clear(); return ESP_OK; }
inline int nvs_commit(nvs_handle_t) { return ESP_OK; }
inline void nvs_close(nvs_handle_t) {}
