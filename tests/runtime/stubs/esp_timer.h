#pragma once
#include <cstdint>
inline int64_t test_uptime = 0;
inline int64_t esp_timer_get_time() { return test_uptime; }
