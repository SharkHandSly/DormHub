// SPDX-License-Identifier: Apache-2.0
#include "rgb565_to_rlcd.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <random>
#include <vector>

namespace {

using dormhub::display::ConvertRgb565;
using dormhub::display::Layout;
using dormhub::display::Rectangle;

void Require(bool condition, const char *message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::abort();
    }
}

struct LegacyPixel {
    size_t index;
    uint8_t mask;
};

// Deliberately retain the original division/remainder mapping as an independent
// reference. The optimized implementation processes pairs/quads with shifts.
LegacyPixel LegacyMapping(int width, int height, Layout layout, int x, int y) {
    if (layout == Layout::kLandscape) {
        const int inverse_y = height - 1 - y;
        return {static_cast<size_t>((x / 2) * (height / 4) + inverse_y / 4),
                static_cast<uint8_t>(1U << (7 - (inverse_y % 4 * 2 + x % 2)))};
    }
    return {static_cast<size_t>((y / 2) * (width / 4) + x / 4),
            static_cast<uint8_t>(1U << (7 - (x % 4 * 2 + y % 2)))};
}

std::vector<LegacyPixel> MakeLegacyLut(int width, int height, Layout layout) {
    std::vector<LegacyPixel> lut(static_cast<size_t>(width) * height);
    for (int x = 0; x < width; ++x) {
        for (int y = 0; y < height; ++y) {
            lut[static_cast<size_t>(x) * height + y] =
                LegacyMapping(width, height, layout, x, y);
        }
    }
    return lut;
}

void LegacyConvert(std::vector<uint8_t> &frame,
                   const std::vector<LegacyPixel> &lut, int width, int height,
                   Rectangle rectangle, const uint16_t *source, size_t stride) {
    for (int y = std::max(0, rectangle.y1);
         y <= std::min(height - 1, rectangle.y2); ++y) {
        for (int x = std::max(0, rectangle.x1);
             x <= std::min(width - 1, rectangle.x2); ++x) {
            const uint16_t pixel = source[(y - rectangle.y1) * stride +
                                         (x - rectangle.x1)];
            const auto old = lut[static_cast<size_t>(x) * height + y];
            if (pixel < 0x7fff) frame[old.index] &= ~old.mask;
            else frame[old.index] |= old.mask;
        }
    }
}

size_t case_count = 0;
size_t outside_pixel_checks = 0;
std::mt19937 random_values(0x524c4344);

void CheckCase(int width, int height, Layout layout,
               const std::vector<LegacyPixel> &lut, Rectangle rectangle,
               size_t padding, unsigned pattern) {
    const size_t source_width = rectangle.x2 - rectangle.x1 + 1;
    const size_t source_height = rectangle.y2 - rectangle.y1 + 1;
    const size_t stride = source_width + padding;
    // Leave no trailing row padding: sanitizer catches even a one-pixel overread.
    std::vector<uint16_t> source((source_height - 1) * stride + source_width);
    constexpr uint16_t kBoundaryColors[] = {0, 0x7ffe, 0x7fff, 0x8000, 0xffff};
    for (size_t i = 0; i < source.size(); ++i) {
        if (pattern == 0) source[i] = static_cast<uint16_t>(i);
        else if (pattern == 1) source[i] = kBoundaryColors[i % 5];
        else source[i] = static_cast<uint16_t>(random_values());
    }
    const auto original_source = source;
    const size_t frame_bytes = static_cast<size_t>(width) * height / 8;
    constexpr size_t kGuard = 16;
    std::vector<uint8_t> guarded_frame(frame_bytes + 2 * kGuard, 0xc3);
    for (size_t i = 0; i < frame_bytes; ++i) {
        guarded_frame[kGuard + i] = static_cast<uint8_t>(random_values());
    }
    const std::vector<uint8_t> before(guarded_frame.begin() + kGuard,
                                     guarded_frame.end() - kGuard);
    auto expected = before;
    LegacyConvert(expected, lut, width, height, rectangle, source.data(), stride);
    Require(ConvertRgb565(guarded_frame.data() + kGuard, frame_bytes, width,
                          height, layout, rectangle, source.data(), stride,
                          source.size()), "valid rectangle was rejected");
    if (!std::equal(expected.begin(), expected.end(),
                    guarded_frame.begin() + kGuard)) {
        std::fprintf(stderr, "Case %zu: %dx%d layout=%d rect=%d,%d..%d,%d\n",
                     case_count, width, height, static_cast<int>(layout),
                     rectangle.x1, rectangle.y1, rectangle.x2, rectangle.y2);
        Require(false, "frame differs from original per-pixel LUT");
    }
    Require(source == original_source, "source pixels were modified");
    for (size_t i = 0; i < kGuard; ++i) {
        Require(guarded_frame[i] == 0xc3 &&
                    guarded_frame[kGuard + frame_bytes + i] == 0xc3,
                "write escaped the destination frame");
    }
    // Explicitly verify all outside pixels, including neighboring pixels that
    // occupy the same byte as an odd/partial rectangle boundary.
    for (int x = 0; x < width; ++x) {
        for (int y = 0; y < height; ++y) {
            if (x >= rectangle.x1 && x <= rectangle.x2 &&
                y >= rectangle.y1 && y <= rectangle.y2) continue;
            const auto pixel = lut[static_cast<size_t>(x) * height + y];
            Require((before[pixel.index] & pixel.mask) ==
                        (guarded_frame[kGuard + pixel.index] & pixel.mask),
                    "a pixel outside the rectangle changed");
            ++outside_pixel_checks;
        }
    }
    ++case_count;
}

void TestRectangles(int width, int height, Layout layout, int random_cases) {
    const auto lut = MakeLegacyLut(width, height, layout);
    // A full 120,000-pixel frame covers every RGB565 value and exact threshold.
    for (unsigned pattern = 0; pattern < 3; ++pattern) {
        CheckCase(width, height, layout, lut, {0, 0, width - 1, height - 1},
                  pattern, pattern);
    }
    const Rectangle edges[] = {
        {0, 0, 0, 0}, {width - 1, 0, width - 1, 0},
        {0, height - 1, 0, height - 1},
        {width - 1, height - 1, width - 1, height - 1},
        {1, 1, 1, 1}, {1, 3, 2, 5}, {2, 1, 4, 3}, {3, 3, 7, 7},
        {0, 0, width - 1, 0}, {0, height - 1, width - 1, height - 1},
        {0, 0, 0, height - 1}, {width - 1, 0, width - 1, height - 1},
        {1, 1, width - 2, height - 2},
        {-3, -5, 4, 6}, {width - 4, height - 5, width + 3, height + 2},
        {-1, -1, width, height}, {-9, 3, -1, 9},
        {width, 3, width + 5, 9}, {3, -9, 9, -1},
        {3, height, 9, height + 5},
    };
    for (const auto rectangle : edges) {
        // The inset rectangle is empty on the minimum-sized panels.
        if (rectangle.x2 < rectangle.x1 || rectangle.y2 < rectangle.y1) continue;
        CheckCase(width, height, layout, lut, rectangle, 0, 1);
        CheckCase(width, height, layout, lut, rectangle, 7, 2);
    }
    // Exercise every 2x4 (or 4x2) alignment with odd/even crop dimensions.
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            for (int rectangle_width = 1; rectangle_width <= 7; ++rectangle_width) {
                CheckCase(width, height, layout, lut,
                          {x, y, x + rectangle_width - 1, y + (x + y) % 7},
                          (x + y) % 5, 1);
            }
        }
    }
    for (int i = 0; i < random_cases; ++i) {
        const int x1 = static_cast<int>(random_values() % (width + 80)) - 40;
        const int y1 = static_cast<int>(random_values() % (height + 80)) - 40;
        const int rw = 1 + random_values() % (width + 40);
        const int rh = 1 + random_values() % (height + 40);
        CheckCase(width, height, layout, lut,
                  {x1, y1, x1 + rw - 1, y1 + rh - 1}, random_values() % 17, 2);
    }
}

void TestInvalidInput() {
    std::vector<uint8_t> frame(15000, 0xa5);
    std::vector<uint16_t> pixels(120000, 0xffff);
    const auto before = frame;
    auto rejected = [&](uint8_t *destination, size_t bytes, int width, int height,
                        Layout layout, Rectangle rect, const uint16_t *source,
                        size_t stride, size_t capacity) {
        Require(!ConvertRgb565(destination, bytes, width, height, layout, rect,
                               source, stride, capacity),
                "invalid input was accepted");
        Require(frame == before, "invalid input changed the frame");
    };
    const Rectangle full{0, 0, 399, 299};
    rejected(nullptr, 15000, 400, 300, Layout::kLandscape, full,
             pixels.data(), 400, pixels.size());
    rejected(frame.data(), 15000, 400, 300, Layout::kLandscape, full,
             nullptr, 400, pixels.size());
    rejected(frame.data(), 14999, 400, 300, Layout::kLandscape, full,
             pixels.data(), 400, pixels.size());
    rejected(frame.data(), 15000, 400, 300, Layout::kLandscape, full,
             pixels.data(), 399, pixels.size());
    rejected(frame.data(), 15000, 400, 300, Layout::kLandscape, full,
             pixels.data(), 400, pixels.size() - 1);
    rejected(frame.data(), 15000, 400, 300, Layout::kLandscape, full,
             pixels.data(), 0, pixels.size());
    rejected(frame.data(), 15000, 0, 300, Layout::kLandscape, full,
             pixels.data(), 400, pixels.size());
    rejected(frame.data(), 15000, 400, -4, Layout::kLandscape, full,
             pixels.data(), 400, pixels.size());
    rejected(frame.data(), 15000, 399, 300, Layout::kLandscape, full,
             pixels.data(), 400, pixels.size());
    rejected(frame.data(), 15000, 400, 299, Layout::kLandscape, full,
             pixels.data(), 400, pixels.size());
    rejected(frame.data(), 15000, 398, 300, Layout::kPortrait, full,
             pixels.data(), 400, pixels.size());
    rejected(frame.data(), 15000, 400, 299, Layout::kPortrait, full,
             pixels.data(), 400, pixels.size());
    rejected(frame.data(), 15000, 400, 300, static_cast<Layout>(99), full,
             pixels.data(), 400, pixels.size());
    rejected(frame.data(), 15000, 400, 300, Layout::kLandscape, {2, 0, 1, 0},
             pixels.data(), 400, pixels.size());
    rejected(frame.data(), 15000, 400, 300, Layout::kLandscape, {0, 2, 0, 1},
             pixels.data(), 400, pixels.size());
    rejected(frame.data(), 15000, 400, 300, Layout::kLandscape,
             {INT_MIN, INT_MIN, INT_MAX, INT_MAX}, pixels.data(),
             std::numeric_limits<size_t>::max(),
             std::numeric_limits<size_t>::max());
    rejected(frame.data(), 15000, 400, 300, Layout::kLandscape, {0, 0, 1, 2},
             pixels.data(), std::numeric_limits<size_t>::max(),
             std::numeric_limits<size_t>::max());
    rejected(frame.data(), 15000, INT_MAX - 1, INT_MAX - 3,
             Layout::kLandscape, {0, 0, 0, 0}, pixels.data(), 1, 1);
    Require(ConvertRgb565(frame.data(), frame.size(), 400, 300,
                          Layout::kLandscape, {INT_MAX, 0, INT_MAX, 0},
                          pixels.data(), 1, 1),
            "valid completely outside rectangle was rejected");
    Require(frame == before, "outside rectangle changed the frame");
}

void TestKnownMapping() {
    uint8_t frame[15000]{};
    const uint16_t white = 0x7fff;
    Require(ConvertRgb565(frame, sizeof(frame), 400, 300, Layout::kLandscape,
                          {0, 0, 0, 0}, &white, 1, 1), "top-left conversion");
    Require(frame[74] == 0x02, "top-left panel bit changed");
    Require(ConvertRgb565(frame, sizeof(frame), 400, 300, Layout::kLandscape,
                          {399, 299, 399, 299}, &white, 1, 1),
            "bottom-right conversion");
    Require(frame[14925] == 0x40, "bottom-right panel bit changed");
    const uint16_t boundary[] = {0x7ffe, 0x7fff};
    frame[0] = 0xff;
    Require(ConvertRgb565(frame, sizeof(frame), 400, 300, Layout::kLandscape,
                          {0, 299, 1, 299}, boundary, 2, 2),
            "threshold conversion");
    Require(frame[0] == 0x7f, "0x7fff threshold or pair mask changed");
}

}  // namespace

int main() {
    TestKnownMapping();
    TestInvalidInput();
    TestRectangles(400, 300, Layout::kLandscape, 1200);
    TestRectangles(300, 400, Layout::kPortrait, 250);
    // Minimum valid panels exercise pair/quad tails with clipping on all sides.
    TestRectangles(2, 4, Layout::kLandscape, 100);
    TestRectangles(4, 2, Layout::kPortrait, 100);
    std::printf("RGB565 conversion passed: %zu rectangles, %zu outside-pixel "
                "checks; 120,000-pixel frames match legacy LUT; invalid "
                "capacities and clipping safe\n", case_count, outside_pixel_checks);
}
