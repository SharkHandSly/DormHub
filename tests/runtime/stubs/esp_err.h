#pragma once
using esp_err_t = int;
constexpr int ESP_OK = 0;
constexpr int ESP_FAIL = -1;
constexpr int ESP_ERR_NOT_FOUND = 1;
constexpr int ESP_ERR_TIMEOUT = 2;
constexpr int ESP_ERR_INVALID_STATE = 3;
constexpr int ESP_ERR_NO_MEM = 4;
constexpr int ESP_ERR_INVALID_ARG = 5;
constexpr int ESP_ERR_INVALID_SIZE = 6;
constexpr int ESP_ERR_INVALID_VERSION = 7;
constexpr int ESP_ERR_NOT_SUPPORTED = 8;
inline const char* esp_err_to_name(int) { return "test"; }
