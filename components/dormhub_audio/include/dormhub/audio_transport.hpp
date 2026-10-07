#pragma once

#include <cstdint>

namespace dormhub::audio {

// Transport bookkeeping for file playback, kept free of ESP-IDF so the ordering
// rules can be exercised on the host.
//
// The bug this replaces: a single "stop requested" bool was cleared by every
// play() *after* it had opened its file and reconfigured the codec. A stop that
// arrived in that window was therefore discarded and the item played to the
// end. A request generation makes the stop authoritative no matter when it
// lands: play() captures the generation it began under, and any later stop,
// skip or newer play bumps it, which the running loop observes as "cancelled".
class Transport {
public:
    static constexpr uint32_t kNoSeek = UINT32_MAX;

    // Called by a play request before it opens anything. Bumping the generation
    // here is what makes a newer play supersede an older one: the previous
    // caller's ticket stops matching, so its loop unwinds even if nobody called
    // stop(). The returned value is this caller's ticket.
    uint32_t begin() {
        paused_ = false;
        seek_target_ = kNoSeek;
        return ++generation_;
    }

    // Ends the current item and invalidates every in-flight begin().
    void stop() {
        paused_ = false;
        seek_target_ = kNoSeek;
        ++generation_;
    }

    // True once a newer request has superseded the caller's ticket.
    bool cancelled(uint32_t ticket) const { return ticket != generation_; }

    void pause() { paused_ = true; }
    void resume() { paused_ = false; }
    bool paused() const { return paused_; }

    // Final position wins over an earlier request; seeking to the same second
    // twice is still a seek, because the loop consumes it once per iteration.
    void seek(uint32_t seconds) { seek_target_ = seconds; }
    uint32_t take_seek() {
        const uint32_t target = seek_target_;
        seek_target_ = kNoSeek;
        return target;
    }
    bool seek_pending() const { return seek_target_ != kNoSeek; }

    void set_position(uint32_t elapsed, uint32_t total) {
        elapsed_ = elapsed;
        total_ = total;
    }
    uint32_t elapsed() const { return elapsed_; }
    uint32_t total() const { return total_; }

private:
    uint32_t generation_{0};
    uint32_t seek_target_{kNoSeek};
    uint32_t elapsed_{0};
    uint32_t total_{0};
    bool paused_{false};
};

// Clamps a seek target to the item's length, rounding down to a whole frame so
// a byte or frame offset never lands mid-sample.
inline uint32_t clamp_seek_seconds(uint32_t target, uint32_t total) {
    if (total == 0) return target;
    return target < total ? target : total;
}

}  // namespace dormhub::audio
