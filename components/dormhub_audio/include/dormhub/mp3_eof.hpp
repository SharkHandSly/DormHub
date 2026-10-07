#pragma once

#include <cstdint>
#include <limits>

namespace dormhub::audio {

constexpr uint64_t kUnknownMp3Frames = std::numeric_limits<uint64_t>::max();

// dr_mp3's tagged count getter already removes delay and padding. Its fallback
// scan counts raw frames; reads still skip delay, but do not trim padding.
constexpr uint64_t mp3_output_frame_count(uint64_t getter_frames, uint64_t tagged_raw_frames,
                                         uint32_t delay_frames) {
    if (tagged_raw_frames != kUnknownMp3Frames || getter_frames == kUnknownMp3Frames)
        return getter_frames;
    return getter_frames >= delay_frames ? getter_frames - delay_frames : 0;
}

struct Mp3EofState {
    uint64_t expected_output_frames;
    uint64_t output_frames;
    uint64_t current_raw_frame;
    uint64_t tagged_raw_frames;
    uint32_t delay_frames;
    uint32_t padding_frames;
    uint32_t encoded_frame_frames;
    bool at_end;
    bool source_ok;
};

constexpr bool mp3_eof_complete(const Mp3EofState& state) {
    if (!state.source_ok || state.output_frames == 0 || state.expected_output_frames == 0)
        return false;
    if (state.expected_output_frames == kUnknownMp3Frames) return state.at_end;
    // A normal gapless stream stops at its padding boundary without setting
    // dr_mp3's physical atEnd flag. No tolerance is needed in this path.
    if (state.output_frames >= state.expected_output_frames) return true;

    const uint32_t frame = state.encoded_frame_frames;
    if (!state.at_end || state.tagged_raw_frames == kUnknownMp3Frames ||
        (frame != 1152 && frame != 576) || state.delay_frames == 0 ||
        state.padding_frames <= frame / 2 || state.padding_frames >= frame ||
        state.tagged_raw_frames <= state.current_raw_frame ||
        state.tagged_raw_frames - state.current_raw_frame != frame ||
        state.current_raw_frame < state.delay_frames ||
        state.output_frames != state.current_raw_frame - state.delay_frames)
        return false;

    const uint64_t trim = static_cast<uint64_t>(state.delay_frames) + state.padding_frames;
    // Some Xing/Info counts include one extra encoded frame. Accept only its
    // small, mostly-padding tail, verified in both raw and audible coordinates.
    return state.tagged_raw_frames > trim &&
        state.expected_output_frames == state.tagged_raw_frames - trim &&
        state.expected_output_frames - state.output_frames == frame - state.padding_frames;
}

}  // namespace dormhub::audio
