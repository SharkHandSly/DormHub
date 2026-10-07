#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>
#include "esp_err.h"

namespace dormhub::audio {

enum class PlaybackState : uint8_t { kIdle, kPlaying, kPaused };

constexpr size_t kPlaybackNameCapacity = 256;

struct PlaybackStatus {
    PlaybackState state;
    char name[kPlaybackNameCapacity];
    uint32_t elapsed_seconds;
    uint32_t total_seconds;
    uint8_t volume_percent;
};

struct StreamDiagnostics {
    uint32_t sample_rate;
    uint32_t writes;
    uint32_t refill_overflows;
    uint32_t max_decode_us;
    uint32_t max_sd_read_us;
    uint32_t max_feed_gap_us;
};
StreamDiagnostics stream_diagnostics();

esp_err_t initialize();
bool available();
esp_err_t apply_settings();
void set_alarm(bool active);
bool alarm_active();
esp_err_t play_wav(const char* relative_path);
esp_err_t play_mp3(const char* relative_path);
// Reserve a generation before handing work to an asynchronous player. Passing
// its ticket into play prevents a later stop from being lost before file open.
uint32_t request_playback();
bool playback_request_cancelled(uint32_t ticket);
esp_err_t play_wav(const char* relative_path, uint32_t ticket);
esp_err_t play_mp3(const char* relative_path, uint32_t ticket);
// Ends the current item and invalidates any start that is still opening its
// file, so a stop issued right after a play cannot be swallowed by it.
void stop_playback();
void pause_playback();
void resume_playback();
void seek_playback(uint32_t seconds);
bool playback_active();
PlaybackStatus playback_status();
esp_err_t begin_capture();
esp_err_t read_capture(void* samples, size_t bytes);
void end_capture();
bool microphone_active();

}  // namespace dormhub::audio
