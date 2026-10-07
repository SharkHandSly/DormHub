#pragma once
#include <chrono>
#include <mutex>
#include "FreeRTOS.h"
using SemaphoreHandle_t = std::timed_mutex*;
inline auto xSemaphoreCreateMutex() { return new std::timed_mutex; }
inline int xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t timeout) {
    return mutex->try_lock_for(std::chrono::milliseconds(timeout)) ? pdTRUE : 0;
}
inline void xSemaphoreGive(SemaphoreHandle_t mutex) { mutex->unlock(); }
inline void vSemaphoreDelete(SemaphoreHandle_t mutex) { delete mutex; }
