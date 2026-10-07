// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dormhub::audio {

// Allocate the complete object in PSRAM. All operations (including a reset
// while the consumer holds front()) require the caller's external mutex.
class PcmRing {
public:
    static constexpr size_t kCapacity = 32;
    static constexpr size_t kMaxBytes = 1152 * 2 * sizeof(int16_t);

    struct Slot {
        uint8_t data[kMaxBytes];
        size_t bytes;
        uint32_t frames;
        uint64_t end_frame;
        uint32_t epoch;
    };

    // User-provided construction avoids value-initializing 144 KiB of payload
    // when the caller uses placement-new PcmRing() in its PSRAM allocation.
    PcmRing() {}

    bool push(const void *data, size_t bytes, uint32_t frames,
              uint64_t end_frame, uint32_t epoch) {
        if (epoch != epoch_ || count_ == kCapacity || data == nullptr ||
            bytes == 0 || bytes > kMaxBytes || frames == 0) return false;
        Slot &slot = slots_[(head_ + count_) % kCapacity];
        std::memcpy(slot.data, data, bytes);
        slot.bytes = bytes;
        slot.frames = frames;
        slot.end_frame = end_frame;
        slot.epoch = epoch;
        ++count_;
        queued_frames_ += frames;
        return true;
    }

    // A producer push cannot modify this slot until the consumer calls pop().
    // Release the external queue mutex during a write only if reset/pop are
    // separately serialized with that write by the caller's playback mutex.
    const Slot *front() const { return count_ == 0 ? nullptr : &slots_[head_]; }

    bool pop() {
        if (count_ == 0) return false;
        queued_frames_ -= slots_[head_].frames;
        head_ = (head_ + 1) % kCapacity;
        --count_;
        return true;
    }

    void reset(uint32_t epoch) {
        head_ = 0;
        count_ = 0;
        queued_frames_ = 0;
        epoch_ = epoch;
    }

    size_t count() const { return count_; }
    uint64_t queued_frames() const { return queued_frames_; }
    uint32_t epoch() const { return epoch_; }

private:
    // No constructor or reset writes the payload buffers; old bytes are hidden
    // by count and overwritten only on a successful push in the current epoch.
    Slot slots_[kCapacity];
    size_t head_{0};
    size_t count_{0};
    uint64_t queued_frames_{0};
    uint32_t epoch_{0};
};

}  // namespace dormhub::audio
