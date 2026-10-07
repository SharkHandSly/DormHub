#pragma once
#include <cstdlib>
constexpr unsigned MALLOC_CAP_SPIRAM = 1;
constexpr unsigned MALLOC_CAP_8BIT = 2;
inline void *heap_caps_malloc(size_t bytes, unsigned) { return std::malloc(bytes); }
inline void *heap_caps_calloc(size_t count, size_t bytes, unsigned) {
    return std::calloc(count, bytes);
}
inline void heap_caps_free(void *memory) { std::free(memory); }
