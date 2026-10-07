#pragma once

#include <cstdint>
#include "dormhub/audio.hpp"
#include "dormhub/storage.hpp"

namespace dormhub::player {

enum class Mode : uint8_t { kSequence, kRepeatOne, kRepeatAll, kShuffle };
constexpr uint16_t kNoTrack = UINT16_MAX;
constexpr uint16_t kLibraryCapacity = 500;

struct Status {
    audio::PlaybackStatus playback;
    Mode mode;
    uint16_t track_count;
    uint16_t current_index;
    bool loading;
    bool sd_online;
    esp_err_t last_error;
};

// One firmware-owned worker serves both the device controls and management
// page. A newer play or stop invalidates queued and currently opening work.
esp_err_t initialize();
esp_err_t refresh_library();
esp_err_t library_entry(uint16_t index, storage::AudioEntry* output);
esp_err_t play_index(uint16_t index);
esp_err_t play(const char* name);
esp_err_t toggle();
esp_err_t pause();
esp_err_t resume();
void stop();
esp_err_t seek(uint32_t seconds);
esp_err_t next();
esp_err_t previous();
esp_err_t set_mode(Mode mode);
Status status();
const char* mode_name(Mode mode);

}  // namespace dormhub::player
