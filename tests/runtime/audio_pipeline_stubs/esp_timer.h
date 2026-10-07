#pragma once
#include "pipeline_host.hpp"
inline int64_t esp_timer_get_time() { return pipeline_host::NowUs(); }
