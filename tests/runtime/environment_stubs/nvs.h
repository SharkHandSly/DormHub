#pragma once
#include <cassert>
#include <cstdint>
#include <cstring>
#include "esp_err.h"
using nvs_handle_t = int;
constexpr int NVS_READWRITE = 1;
constexpr int NVS_READONLY = 0;
constexpr int ESP_ERR_NVS_NOT_FOUND = 101;
inline esp_err_t test_nvs_open_result = ESP_OK;
inline esp_err_t test_nvs_read_result = ESP_OK;
inline esp_err_t test_nvs_set_result = ESP_OK;
inline esp_err_t test_nvs_commit_result = ESP_OK;
inline bool test_nvs_exists;
inline int32_t test_nvs_offset;
inline int32_t test_nvs_staged_offset;
inline unsigned test_nvs_writes;
inline unsigned test_nvs_commits;
inline int nvs_open(const char* name, int, nvs_handle_t* handle) {
    assert(std::strcmp(name, "envcal") == 0);
    *handle = 1;
    return test_nvs_open_result;
}
inline int nvs_get_i32(nvs_handle_t, const char* key, int32_t* output) {
    assert(std::strcmp(key, "temp_offset") == 0);
    if (test_nvs_read_result != ESP_OK) return test_nvs_read_result;
    if (!test_nvs_exists) return ESP_ERR_NVS_NOT_FOUND;
    *output = test_nvs_offset;
    return ESP_OK;
}
inline int nvs_set_i32(nvs_handle_t, const char* key, int32_t value) {
    assert(std::strcmp(key, "temp_offset") == 0);
    ++test_nvs_writes;
    if (test_nvs_set_result == ESP_OK) test_nvs_staged_offset = value;
    return test_nvs_set_result;
}
inline int nvs_commit(nvs_handle_t) {
    ++test_nvs_commits;
    if (test_nvs_commit_result == ESP_OK) {
        test_nvs_offset = test_nvs_staged_offset;
        test_nvs_exists = true;
    }
    return test_nvs_commit_result;
}
inline void nvs_close(nvs_handle_t) {}
