#define DR_MP3_IMPLEMENTATION
#include "dr_mp3.h"
#include "dormhub/mp3_eof.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

using dormhub::audio::Mp3EofState;
using dormhub::audio::kUnknownMp3Frames;
using dormhub::audio::mp3_eof_complete;
using dormhub::audio::mp3_output_frame_count;

using Bytes = std::vector<unsigned char>;

static uint32_t read_be32(const Bytes& bytes, size_t offset) {
    assert(offset + 4 <= bytes.size());
    return (uint32_t(bytes[offset]) << 24) | (uint32_t(bytes[offset + 1]) << 16) |
           (uint32_t(bytes[offset + 2]) << 8) | bytes[offset + 3];
}

static void write_be32(Bytes& bytes, size_t offset, uint32_t value) {
    assert(offset + 4 <= bytes.size());
    for (size_t index = 0; index < 4; ++index)
        bytes[offset + index] = static_cast<unsigned char>(value >> (24 - 8 * index));
}

static size_t tag_offset(const Bytes& bytes) {
    for (size_t offset = 0; offset + 12 <= std::min<size_t>(bytes.size(), 576); ++offset)
        if (std::memcmp(bytes.data() + offset, "Info", 4) == 0 ||
            std::memcmp(bytes.data() + offset, "Xing", 4) == 0)
            return offset;
    assert(false && "fixture must have an Info/Xing tag");
    return 0;
}

static Bytes extra_declared_frames(Bytes bytes, uint32_t extra) {
    const size_t offset = tag_offset(bytes);
    assert((read_be32(bytes, offset + 4) & 1) != 0);
    write_be32(bytes, offset + 8, read_be32(bytes, offset + 8) + extra);
    return bytes;
}

static Bytes unknown_declared_frames(Bytes bytes) {
    const size_t offset = tag_offset(bytes);
    write_be32(bytes, offset + 4, read_be32(bytes, offset + 4) & ~uint32_t(1));
    // Removing the optional count shifts the remaining tag fields, including
    // the LAME delay/padding metadata, within the fixed-size metadata frame.
    assert(bytes.size() >= 288);
    std::memmove(bytes.data() + offset + 8, bytes.data() + offset + 12,
                 288 - offset - 12);
    std::fill(bytes.begin() + 284, bytes.begin() + 288, 0);
    return bytes;
}

struct Decoder {
    const Bytes& bytes;
    size_t cursor{};
    bool fail_at_eof{};
    bool source_failed{};
    drmp3 mp3{};
    uint64_t getter_frames{};
    uint64_t expected_frames{};
    uint64_t produced_frames{};

    static size_t read_bytes(void* context, void* output, size_t requested) {
        auto& decoder = *static_cast<Decoder*>(context);
        const size_t count = std::min(requested, decoder.bytes.size() - decoder.cursor);
        if (count == 0 && decoder.fail_at_eof) decoder.source_failed = true;
        std::memcpy(output, decoder.bytes.data() + decoder.cursor, count);
        decoder.cursor += count;
        return count;
    }

    static drmp3_bool32 seek_bytes(void* context, int offset, drmp3_seek_origin origin) {
        auto& decoder = *static_cast<Decoder*>(context);
        const int64_t base = origin == DRMP3_SEEK_SET ? 0 :
                             origin == DRMP3_SEEK_CUR ? int64_t(decoder.cursor) :
                             int64_t(decoder.bytes.size());
        const int64_t target = base + offset;
        if (target < 0 || uint64_t(target) > decoder.bytes.size()) return DRMP3_FALSE;
        decoder.cursor = static_cast<size_t>(target);
        return DRMP3_TRUE;
    }

    static drmp3_bool32 tell_bytes(void* context, drmp3_int64* position) {
        *position = static_cast<drmp3_int64>(static_cast<Decoder*>(context)->cursor);
        return DRMP3_TRUE;
    }

    explicit Decoder(const Bytes& source) : bytes(source) {
        assert(drmp3_init(&mp3, read_bytes, seek_bytes, tell_bytes, nullptr, this, nullptr));
        assert(mp3.channels == 2 && mp3.sampleRate == 48000);
        getter_frames = drmp3_get_pcm_frame_count(&mp3);
        expected_frames = mp3_output_frame_count(getter_frames, mp3.totalPCMFrameCount,
                                                mp3.delayInPCMFrames);
    }

    ~Decoder() { drmp3_uninit(&mp3); }
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    uint64_t read(uint64_t frames) {
        std::array<drmp3_int16, 2 * 1152> pcm{};
        assert(frames <= 1152);
        const uint64_t count = drmp3_read_pcm_frames_s16(&mp3, frames, pcm.data());
        produced_frames += count;
        return count;
    }

    void finish() {
        while (read(1152) != 0) {}
    }

    Mp3EofState state(bool source_ok = true) const {
        return {expected_frames, produced_frames, mp3.currentPCMFrame,
                mp3.totalPCMFrameCount, mp3.delayInPCMFrames, mp3.paddingInPCMFrames,
                mp3.pcmFramesConsumedInMP3Frame + mp3.pcmFramesRemainingInMP3Frame,
                mp3.atEnd != 0, source_ok && !source_failed};
    }

    // dr_mp3 uses raw coordinates for forward seeks but skips encoder delay
    // automatically after resetting. Mirror the firmware's audible seek fix.
    void seek(uint64_t audible_target) {
        const uint64_t desired_raw = audible_target + mp3.delayInPCMFrames;
        if (audible_target == 0) {
            assert(drmp3_seek_to_pcm_frame(&mp3, 0));
        } else if (desired_raw < mp3.currentPCMFrame ||
                   mp3.currentPCMFrame < mp3.delayInPCMFrames) {
            assert(drmp3_seek_to_pcm_frame(&mp3, 0));
            assert(drmp3_seek_to_pcm_frame(&mp3, audible_target));
        } else {
            assert(drmp3_seek_to_pcm_frame(&mp3, desired_raw));
        }
        produced_frames = audible_target;
        if (audible_target == 0) {
            assert(mp3.currentPCMFrame == 0);
        } else {
            assert(mp3.currentPCMFrame >= mp3.delayInPCMFrames);
            assert(mp3.currentPCMFrame - mp3.delayInPCMFrames == audible_target);
        }
    }
};

static void describe(const char* name, const Decoder& decoder) {
    const auto state = decoder.state();
    std::cout << name << ": getter=" << decoder.getter_frames
              << " expected=" << state.expected_output_frames
              << " output=" << state.output_frames << " current=" << state.current_raw_frame
              << " raw=" << state.tagged_raw_frames << " delay=" << state.delay_frames
              << " padding=" << state.padding_frames << " frame=" << state.encoded_frame_frames
              << " atEnd=" << state.at_end << '\n';
}

static void actual_decoder_eof_tests(const Bytes& fixture) {
    Decoder complete(fixture);
    complete.finish();
    describe("original", complete);
    assert(complete.expected_frames == 16320);
    assert(complete.produced_frames == complete.expected_frames);
    assert(!complete.state().at_end);  // normal gapless padding boundary
    assert(mp3_eof_complete(complete.state()));
    assert(!mp3_eof_complete(complete.state(false)));
    assert(mp3_output_frame_count(complete.getter_frames, complete.mp3.totalPCMFrameCount,
                                  complete.mp3.delayInPCMFrames) == complete.getter_frames);

    const Bytes one_extra_bytes = extra_declared_frames(fixture, 1);
    Decoder one_extra(one_extra_bytes);
    one_extra.finish();
    describe("Xing count +1", one_extra);
    const auto one = one_extra.state();
    assert(one.tagged_raw_frames - one.current_raw_frame == 1152);
    assert(one.padding_frames > 576 && one.padding_frames < 1152);
    assert(one.output_frames == one.current_raw_frame - one.delay_frames);
    assert(one.expected_output_frames - one.output_frames == 1152 - one.padding_frames);
    assert(one.at_end);
    assert(mp3_eof_complete(one));
    assert(!mp3_eof_complete(one_extra.state(false)));

    Decoder io_error(one_extra_bytes);
    io_error.fail_at_eof = true;
    io_error.finish();
    assert(io_error.source_failed);
    assert(!mp3_eof_complete(io_error.state()));

    const Bytes two_extra_bytes = extra_declared_frames(fixture, 2);
    Decoder two_extra(two_extra_bytes);
    two_extra.finish();
    describe("Xing count +2", two_extra);
    assert(two_extra.mp3.totalPCMFrameCount - two_extra.mp3.currentPCMFrame == 2304);
    assert(!mp3_eof_complete(two_extra.state()));

    // The fixed fixture is 96 kb/s CBR at 48 kHz: all encoded frames are 288 B.
    assert(fixture.size() % 288 == 0);
    for (size_t offset = 0; offset < fixture.size(); offset += 288) {
        assert(fixture[offset] == 0xff && (fixture[offset + 1] & 0xfe) == 0xfa);
        assert((fixture[offset + 2] & 0xfc) == 0x74);
    }
    Bytes truncated_bytes(fixture.begin(), fixture.end() - 2 * 288);
    Decoder truncated(truncated_bytes);
    truncated.finish();
    describe("two compressed frames removed", truncated);
    assert(truncated.mp3.totalPCMFrameCount - truncated.mp3.currentPCMFrame >= 2304);
    assert(!mp3_eof_complete(truncated.state()));

    const Bytes unknown_bytes = unknown_declared_frames(fixture);
    Decoder unknown(unknown_bytes);
    assert(unknown.mp3.totalPCMFrameCount == kUnknownMp3Frames);
    assert(unknown.mp3.delayInPCMFrames == complete.mp3.delayInPCMFrames);
    assert(unknown.mp3.paddingInPCMFrames == complete.mp3.paddingInPCMFrames);
    unknown.finish();
    describe("unknown count, retained LAME gapless tag", unknown);
    assert(unknown.expected_frames == unknown.getter_frames - unknown.mp3.delayInPCMFrames);
    assert(unknown.produced_frames == unknown.expected_frames);
    assert(unknown.produced_frames != unknown.expected_frames - unknown.mp3.paddingInPCMFrames);
    assert(mp3_eof_complete(unknown.state()));
    assert(!mp3_eof_complete(unknown.state(false)));
}

static void seek_eof_tests(const Bytes& fixture, const char* name) {
    // Before the coordinate fix, seeking forward after reading produces a
    // counter ahead by the encoder delay. Pin the actual vendor behavior.
    Decoder legacy(fixture);
    assert(legacy.read(1152) == 1152);
    assert(drmp3_seek_to_pcm_frame(&legacy.mp3, 8000));
    assert(legacy.mp3.currentPCMFrame == 8000);
    assert(legacy.mp3.currentPCMFrame - legacy.mp3.delayInPCMFrames != 8000);

    for (int scenario = 0; scenario < 5; ++scenario) {
        Decoder decoder(fixture);
        switch (scenario) {
            case 0: decoder.seek(8000); break;  // just initialized
            case 1: decoder.read(1152); decoder.seek(8000); break;  // forward
            case 2: decoder.seek(9000); decoder.read(1152); decoder.seek(2000); break;
            case 3: decoder.seek(9000); decoder.seek(0); decoder.seek(8000); break;
            case 4: decoder.seek(1); decoder.read(1152); decoder.seek(1); break;
        }
        decoder.finish();
        assert(decoder.produced_frames == decoder.mp3.currentPCMFrame - decoder.mp3.delayInPCMFrames);
        assert(mp3_eof_complete(decoder.state()));
        assert(!mp3_eof_complete(decoder.state(false)));
    }
    std::cout << name << ": init/forward/backward/reset/boundary seeks preserve audible coordinates\n";
}

static void policy_guard_tests() {
    // Match the hardware report exactly, then test each independent guard.
    const Mp3EofState hardware{4918125, 4917935, 4919040, 4920192, 1105, 962, 1152, true, true};
    assert(mp3_eof_complete(hardware));
    auto state = hardware;
    state.at_end = false;
    assert(!mp3_eof_complete(state));
    state = hardware; state.source_ok = false;
    assert(!mp3_eof_complete(state));
    state = hardware; state.tagged_raw_frames = kUnknownMp3Frames;
    assert(!mp3_eof_complete(state));
    state = hardware; state.delay_frames = 0;
    assert(!mp3_eof_complete(state));
    state = hardware; state.padding_frames = 576;
    assert(!mp3_eof_complete(state));
    state = hardware; state.padding_frames = 1152;
    assert(!mp3_eof_complete(state));
    state = hardware; state.encoded_frame_frames = 1024;
    assert(!mp3_eof_complete(state));
    state = hardware; state.current_raw_frame -= 1152; state.output_frames -= 1152;
    assert(!mp3_eof_complete(state));
    state = hardware; state.current_raw_frame--;
    assert(!mp3_eof_complete(state));
    state = hardware; state.output_frames--;
    assert(!mp3_eof_complete(state));
    state = hardware; state.expected_output_frames++;
    assert(!mp3_eof_complete(state));
    state = hardware; state.current_raw_frame = 0;
    assert(!mp3_eof_complete(state));

    // The MPEG-2/2.5 branch has 576 decoded samples per encoded frame.
    const Mp3EofState low_rate{5027, 4900, 6000, 6576, 1100, 449, 576, true, true};
    assert(mp3_eof_complete(low_rate));
    state = low_rate; state.padding_frames = 288;
    assert(!mp3_eof_complete(state));
    state = low_rate; state.current_raw_frame -= 576; state.output_frames -= 576;
    assert(!mp3_eof_complete(state));

    state = hardware; state.expected_output_frames = kUnknownMp3Frames;
    assert(mp3_eof_complete(state));
    state.at_end = false;
    assert(!mp3_eof_complete(state));
    state.at_end = true; state.source_ok = false;
    assert(!mp3_eof_complete(state));
    state.source_ok = true; state.output_frames = 0;
    assert(!mp3_eof_complete(state));
    state = hardware; state.expected_output_frames = state.output_frames;
    state.at_end = false;
    assert(mp3_eof_complete(state));
    state.source_ok = false;
    assert(!mp3_eof_complete(state));
    state = hardware; state.expected_output_frames = 0;
    assert(!mp3_eof_complete(state));

    assert(mp3_output_frame_count(10000, kUnknownMp3Frames, 1105) == 8895);
    assert(mp3_output_frame_count(10000, 12000, 1105) == 10000);
    assert(mp3_output_frame_count(100, kUnknownMp3Frames, 1105) == 0);
    assert(mp3_output_frame_count(kUnknownMp3Frames, kUnknownMp3Frames, 1105) == kUnknownMp3Frames);
}

int main(int argc, char** argv) {
    std::cout << std::unitbuf;
    assert(argc == 2);
    std::ifstream input(argv[1], std::ios::binary);
    assert(input);
    const Bytes fixture{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    assert(!fixture.empty());
    actual_decoder_eof_tests(fixture);
    seek_eof_tests(fixture, "original");
    seek_eof_tests(extra_declared_frames(fixture, 1), "Xing count +1");
    policy_guard_tests();
    std::cout << "MP3 EOF decoder/policy tests passed\n";
}
