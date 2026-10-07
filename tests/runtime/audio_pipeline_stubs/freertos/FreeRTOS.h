#pragma once
#include "pipeline_host.hpp"
using TickType_t = uint32_t;
using BaseType_t = int;
using UBaseType_t = unsigned;
using StaticSemaphore_t = pipeline_host::Semaphore;
using SemaphoreHandle_t = pipeline_host::Semaphore *;
using TaskHandle_t = pipeline_host::Task *;
constexpr BaseType_t pdTRUE = 1;
constexpr BaseType_t pdFALSE = 0;
constexpr BaseType_t pdPASS = 1;
constexpr TickType_t portMAX_DELAY = UINT32_MAX;
constexpr TickType_t pdMS_TO_TICKS(uint32_t ms) { return (ms + 9) / 10; }
