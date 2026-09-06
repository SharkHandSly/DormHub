#pragma once

#include <ctime>

#include "esp_err.h"

namespace dormhub::scheduler {

esp_err_t initialize();
bool tick(time_t now, const std::tm& local);
esp_err_t snooze(time_t now);
void dismiss();
bool ringing();
void dismiss_reminder();
bool reminder_active();

}  // namespace dormhub::scheduler
