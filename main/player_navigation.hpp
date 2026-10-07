#pragma once

#include <cstdint>

namespace dormhub {

// The board has one button: selecting and executing are separate gestures.
// Library entries, refresh, and return remain reachable even with no files.
struct PlayerNavigation {
    uint8_t control{};
    bool library{};
    uint16_t cursor{};

    void open_library(uint16_t count, uint16_t current) {
        library = true;
        cursor = current < count ? current : 0;
    }

    void reconcile(uint16_t count) {
        if (cursor > count + 1U) cursor = count + 1U;
    }

    void move(bool forward, uint16_t tracks, uint8_t controls) {
        if (library) {
            reconcile(tracks);
            const uint16_t last = tracks + 1U;
            cursor = forward ? (cursor == last ? 0 : cursor + 1U)
                             : (cursor == 0 ? last : cursor - 1U);
        } else if (controls != 0) {
            if (control >= controls) control = 0;
            control = forward ? (control + 1U) % controls
                              : (control == 0 ? controls - 1U : control - 1U);
        }
    }

    uint16_t top(uint16_t count) const {
        if (count == 0) return 0;
        const uint16_t row = cursor < count ? cursor : count - 1U;
        return row / 4U * 4U;
    }
};

}  // namespace dormhub
