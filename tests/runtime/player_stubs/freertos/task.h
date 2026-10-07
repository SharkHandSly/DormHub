#pragma once
#include <atomic>
#include <thread>
#include "FreeRTOS.h"
inline std::atomic_bool test_task_stop{false};
inline std::thread test_worker;
inline bool test_task_create_fails;
inline uint32_t test_task_stack;
inline unsigned test_task_priority;
inline int test_task_core = -1;
inline int xTaskCreate(void (*function)(void*), const char*, uint32_t, void* argument, int, void*) {
    if (test_task_create_fails) return 0;
    test_worker = std::thread([=] { try { function(argument); } catch (int) {} });
    return pdPASS;
}
inline int xTaskCreatePinnedToCore(void (*function)(void*), const char* name, uint32_t stack,
                                  void* argument, unsigned priority, void* handle, int core) {
    test_task_stack = stack;
    test_task_priority = priority;
    test_task_core = core;
    return xTaskCreate(function, name, stack, argument, priority, handle);
}
inline void vTaskDelay(TickType_t ticks) {
    if (test_task_stop) throw 0;
    std::this_thread::sleep_for(std::chrono::milliseconds(ticks));
}
