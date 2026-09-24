#pragma once
#include <cstddef>
inline void (*test_pending_task)(void*) = nullptr;
inline int xTaskCreateWithCaps(void (*task)(void*), const char*, size_t, void*, int, void*, int) {
    test_pending_task = task;
    return 1;
}
inline void vTaskDeleteWithCaps(void*) {}
