// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>

namespace dormhub::display {

enum class Layout { kLandscape, kPortrait };

// Inclusive coordinates. The source starts at (x1, y1), before clipping.
struct Rectangle {
    int32_t x1;
    int32_t y1;
    int32_t x2;
    int32_t y2;
};

// Convert into the existing one-bit panel frame, preserving every bit outside
// the clipped rectangle. Source stride/capacity are in RGB565 pixels; frame
// capacity is in bytes. Invalid dimensions or capacities leave the frame intact.
// Landscape requires an even width and height divisible by four; portrait
// requires a width divisible by four and an even height, as in the panel LUT.
// This function has no allocation, lookup tables, or frame-sized stack storage.
bool ConvertRgb565(uint8_t *frame, size_t frame_capacity, int32_t panel_width,
                   int32_t panel_height, Layout layout, Rectangle rectangle,
                   const uint16_t *source, size_t source_stride,
                   size_t source_capacity);

}  // namespace dormhub::display
