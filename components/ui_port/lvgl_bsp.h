// Derived from Waveshare ESP32-S3-RLCD-4.2 09_LVGL_V9_Test.
// Modified for DormHub: owns the board display bridge and reports failures.
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "esp_err.h"

esp_err_t UiPort_Init();
bool UiPort_Lock(int timeout_ms);
void UiPort_Unlock();
