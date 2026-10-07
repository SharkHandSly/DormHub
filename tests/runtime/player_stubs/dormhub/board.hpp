#pragma once
#include <atomic>
#include <chrono>
#include <mutex>
#include "esp_err.h"
inline std::atomic_bool test_sd_online{true};
inline std::atomic<int> test_sd_lock_result{ESP_OK};
inline std::atomic<unsigned> test_sd_fail_next_locks{0};
inline std::timed_mutex test_sd_mutex;
inline thread_local bool test_sd_locked;
inline void (*test_sd_unlock_hook)();
namespace dormhub::board {
inline bool sd_mounted() { return test_sd_online; }
inline esp_err_t sd_lock(uint32_t timeout_ms) {
    const esp_err_t result = test_sd_lock_result;
    if (result != ESP_OK) return result;
    unsigned remaining = test_sd_fail_next_locks;
    while (remaining != 0) {
        if (test_sd_fail_next_locks.compare_exchange_weak(remaining, remaining - 1))
            return ESP_ERR_TIMEOUT;
    }
    if (!test_sd_mutex.try_lock_for(std::chrono::milliseconds(timeout_ms))) return ESP_ERR_TIMEOUT;
    test_sd_locked = true;
    return ESP_OK;
}
inline void sd_unlock() {
    test_sd_locked = false;
    test_sd_mutex.unlock();
    if (test_sd_unlock_hook != nullptr) test_sd_unlock_hook();
}
}
