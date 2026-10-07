#pragma once
#include <cstdlib>
constexpr int MALLOC_CAP_SPIRAM = 1;
constexpr int MALLOC_CAP_8BIT = 2;
inline void* heap_caps_calloc(size_t count, size_t size, int) {
    return std::calloc(count, size);
}
inline void heap_caps_free(void* memory) { std::free(memory); }
