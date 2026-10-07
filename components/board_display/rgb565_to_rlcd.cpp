// SPDX-License-Identifier: Apache-2.0
#include "rgb565_to_rlcd.h"

#include <limits>

namespace dormhub::display {
namespace {

constexpr uint16_t kWhiteThreshold = 0x7fff;

void WriteBit(uint8_t &destination, uint8_t mask, uint16_t pixel) {
    destination = static_cast<uint8_t>(
        (destination & ~mask) | (pixel >= kWhiteThreshold ? mask : 0));
}

}  // namespace

bool ConvertRgb565(uint8_t *frame, size_t frame_capacity, int32_t panel_width,
                   int32_t panel_height, Layout layout, Rectangle rectangle,
                   const uint16_t *source, size_t source_stride,
                   size_t source_capacity) {
    if (frame == nullptr || source == nullptr || panel_width <= 0 ||
        panel_height <= 0 || rectangle.x2 < rectangle.x1 ||
        rectangle.y2 < rectangle.y1) {
        return false;
    }
    if (layout == Layout::kLandscape) {
        if ((panel_width & 1) != 0 || (panel_height & 3) != 0) return false;
    } else if (layout == Layout::kPortrait) {
        if ((panel_width & 3) != 0 || (panel_height & 1) != 0) return false;
    } else {
        return false;
    }

    const uint64_t frame_bytes =
        static_cast<uint64_t>(panel_width) * panel_height / 8;
    const uint64_t source_width =
        static_cast<int64_t>(rectangle.x2) - rectangle.x1 + 1;
    const uint64_t source_height =
        static_cast<int64_t>(rectangle.y2) - rectangle.y1 + 1;
    constexpr size_t kMaxSize = std::numeric_limits<size_t>::max();
    if (frame_bytes > frame_capacity || source_width > source_stride ||
        source_width > kMaxSize || source_height > kMaxSize ||
        source_stride == 0 ||
        source_height - 1 > (kMaxSize - source_width) / source_stride) {
        return false;
    }
    const size_t source_span =
        static_cast<size_t>(source_height - 1) * source_stride +
        static_cast<size_t>(source_width);
    if (source_span > source_capacity ||
        source_span > static_cast<size_t>(
                          std::numeric_limits<ptrdiff_t>::max()) /
                          sizeof(uint16_t)) {
        return false;
    }

    const int32_t left = rectangle.x1 < 0 ? 0 : rectangle.x1;
    const int32_t top = rectangle.y1 < 0 ? 0 : rectangle.y1;
    const int32_t right = rectangle.x2 >= panel_width ? panel_width - 1
                                                     : rectangle.x2;
    const int32_t bottom = rectangle.y2 >= panel_height ? panel_height - 1
                                                       : rectangle.y2;
    if (left > right || top > bottom) return true;

    for (int32_t y = top; y <= bottom; ++y) {
        const uint16_t *pixels =
            source + static_cast<size_t>(static_cast<int64_t>(y) -
                                         rectangle.y1) * source_stride +
            static_cast<size_t>(static_cast<int64_t>(left) - rectangle.x1);
        int32_t x = left;
        if (layout == Layout::kLandscape) {
            const size_t column_stride = static_cast<size_t>(panel_height) >> 2;
            const uint32_t inverse_y = panel_height - 1 - y;
            const unsigned shift = 6 - ((inverse_y & 3) << 1);
            const uint8_t pair_mask = static_cast<uint8_t>(3U << shift);
            size_t index = (static_cast<size_t>(x) >> 1) * column_stride +
                           (inverse_y >> 2);
            if ((x & 1) != 0) {
                WriteBit(frame[index], static_cast<uint8_t>(1U << shift),
                         *pixels++);
                ++x;
                index += column_stride;
            }
            // The source remains sequential. Two horizontal pixels share a
            // panel byte: one read/modify/write instead of two LUT lookups.
            for (; x < right; x += 2, index += column_stride) {
                const unsigned first = *pixels++ >= kWhiteThreshold ? 2U : 0U;
                const unsigned second = *pixels++ >= kWhiteThreshold ? 1U : 0U;
                frame[index] = static_cast<uint8_t>(
                    (frame[index] & ~pair_mask) | ((first | second) << shift));
            }
            if (x == right) {
                WriteBit(frame[index], static_cast<uint8_t>(2U << shift),
                         *pixels);
            }
        } else {
            const size_t row_base = (static_cast<size_t>(y) >> 1) *
                                    (static_cast<size_t>(panel_width) >> 2);
            const unsigned row_bit = static_cast<unsigned>(y) & 1;
            while ((x & 3) != 0 && x <= right) {
                const uint8_t mask = static_cast<uint8_t>(
                    0x80U >> (((static_cast<unsigned>(x) & 3) << 1) | row_bit));
                WriteBit(frame[row_base + (static_cast<size_t>(x) >> 2)], mask,
                         *pixels++);
                ++x;
            }
            size_t index = row_base + (static_cast<size_t>(x) >> 2);
            const uint8_t row_mask = static_cast<uint8_t>(0xaaU >> row_bit);
            for (; right - x >= 3; x += 4, ++index) {
                unsigned bits = *pixels++ >= kWhiteThreshold ? 0x80U : 0U;
                bits |= *pixels++ >= kWhiteThreshold ? 0x20U : 0U;
                bits |= *pixels++ >= kWhiteThreshold ? 0x08U : 0U;
                bits |= *pixels++ >= kWhiteThreshold ? 0x02U : 0U;
                frame[index] = static_cast<uint8_t>(
                    (frame[index] & ~row_mask) | (bits >> row_bit));
            }
            for (; x <= right; ++x) {
                const uint8_t mask = static_cast<uint8_t>(
                    0x80U >> (((static_cast<unsigned>(x) & 3) << 1) | row_bit));
                WriteBit(frame[index], mask, *pixels++);
            }
        }
    }
    return true;
}

}  // namespace dormhub::display
