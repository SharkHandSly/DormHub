#pragma once
#include <cassert>
#include <cstring>
#include "esp_err.h"
using nvs_handle_t = int;
constexpr int NVS_READWRITE = 1;
constexpr int NVS_READONLY = 0;
inline uint8_t test_saved_mode = 0;
inline uint8_t test_staged_mode = 0;
inline esp_err_t test_nvs_error = ESP_OK;
inline esp_err_t nvs_open(const char* name, int, nvs_handle_t* output) {
    assert(std::strcmp(name, "player") == 0);
    *output = 1;
    return ESP_OK;
}
inline esp_err_t nvs_get_u8(nvs_handle_t, const char* key, uint8_t* output) {
    assert(std::strcmp(key, "mode") == 0);
    *output = test_saved_mode;
    return ESP_OK;
}
inline esp_err_t nvs_set_u8(nvs_handle_t, const char* key, uint8_t value) {
    assert(std::strcmp(key, "mode") == 0);
    test_staged_mode = value;
    return ESP_OK;
}
inline esp_err_t nvs_commit(nvs_handle_t) {
    if (test_nvs_error == ESP_OK) test_saved_mode = test_staged_mode;
    return test_nvs_error;
}
inline void nvs_close(nvs_handle_t) {}
