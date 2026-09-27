#pragma once
#include <cstdint>
inline uint32_t esp_crc32_le(uint32_t crc, const uint8_t* bytes, uint32_t size) {
    crc = ~crc;
    while (size--) {
        crc ^= *bytes++;
        for (int i = 0; i < 8; ++i) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320U : 0);
    }
    return ~crc;
}
