#pragma once
struct StaticSemaphore_t {};
using SemaphoreHandle_t = StaticSemaphore_t*;
inline auto xSemaphoreCreateMutexStatic(StaticSemaphore_t* storage) { return storage; }
inline auto xSemaphoreCreateRecursiveMutexStatic(StaticSemaphore_t* storage) { return storage; }
inline int xSemaphoreTake(SemaphoreHandle_t, unsigned) { return 1; }
inline int xSemaphoreTakeRecursive(SemaphoreHandle_t, unsigned) { return 1; }
inline void xSemaphoreGive(SemaphoreHandle_t) {}
inline void xSemaphoreGiveRecursive(SemaphoreHandle_t) {}
inline void vSemaphoreDelete(SemaphoreHandle_t) {}
