#pragma once
#include <cstdlib>
#include <cstdint>
#include <unordered_set>
constexpr uint32_t MALLOC_CAP_8BIT = 1;
constexpr uint32_t MALLOC_CAP_SPIRAM = 2;
inline bool test_fail_psram;
inline bool test_fail_all_heap;
inline unsigned test_psram_allocations;
inline unsigned test_internal_allocations;
inline unsigned test_successful_allocations_left = UINT32_MAX;
inline std::unordered_set<void*> test_heap_live;
inline void* heap_caps_calloc(size_t count, size_t size, uint32_t capabilities) {
    if (capabilities & MALLOC_CAP_SPIRAM) ++test_psram_allocations;
    else ++test_internal_allocations;
    if (test_fail_all_heap || test_successful_allocations_left == 0 ||
        (test_fail_psram && (capabilities & MALLOC_CAP_SPIRAM))) return nullptr;
    void* memory = std::calloc(count, size);
    if (memory != nullptr) {
        test_heap_live.insert(memory);
        if (test_successful_allocations_left != UINT32_MAX) --test_successful_allocations_left;
    }
    return memory;
}
inline void heap_caps_free(void* memory) {
    if (memory != nullptr) test_heap_live.erase(memory);
    std::free(memory);
}
