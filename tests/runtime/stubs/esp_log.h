#pragma once
// Evaluate arguments so host builds retain useful unused-variable diagnostics.
inline void test_log(const char*, const char*, ...) {}
#define ESP_LOGI(...) test_log(__VA_ARGS__)
#define ESP_LOGW(...) test_log(__VA_ARGS__)
