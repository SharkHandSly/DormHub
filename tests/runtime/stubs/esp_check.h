#pragma once
#define ESP_RETURN_ON_ERROR(call, tag, ...) do { const auto test_result = (call); if (test_result != ESP_OK) return test_result; } while (0)
