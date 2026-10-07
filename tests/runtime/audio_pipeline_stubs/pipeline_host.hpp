#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <thread>

namespace pipeline_host {
struct Semaphore { std::timed_mutex mutex; };
struct Task {
    std::thread thread;
    std::mutex mutex;
    std::condition_variable condition;
    uint32_t notifications{};
};
struct TaskShutdown {};
using Clock = std::chrono::steady_clock;
int64_t NowUs();
void SleepUs(int64_t duration);
extern std::atomic_bool shutdown;
extern thread_local Task *current_task;
}
