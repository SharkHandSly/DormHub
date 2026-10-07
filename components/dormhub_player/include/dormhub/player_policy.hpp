#pragma once
#include <cstdint>
#include "dormhub/player.hpp"

namespace dormhub::player {

// Natural EOF in sequence mode stops at the final item. An explicit skip wraps
// so both ends of the library remain reachable, including in repeat-one mode.
inline uint16_t next_index(Mode mode, uint16_t current, uint16_t count,
                           bool natural_end, uint32_t random) {
    if (count == 0) return kNoTrack;
    if (current >= count) return 0;
    if (natural_end && mode == Mode::kRepeatOne) return current;
    if (mode == Mode::kShuffle && count > 1) {
        return static_cast<uint16_t>((current + 1 + random % (count - 1)) % count);
    }
    if (current + 1 < count) return current + 1;
    return natural_end && mode == Mode::kSequence ? kNoTrack : 0;
}

}  // namespace dormhub::player
