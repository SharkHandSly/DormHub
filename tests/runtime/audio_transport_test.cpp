// Pins the playback transport ordering rules. The bug these cover was not a
// missing feature but a lost request: stop() cleared a flag that play() set
// again after opening its file, so a stop landing in that window did nothing.
#include <cassert>
#include <cstdio>

#include "dormhub/audio_transport.hpp"

using dormhub::audio::Transport;
using dormhub::audio::clamp_seek_seconds;

static void stop_before_open_wins() {
    Transport transport;
    // A play request captures its ticket, then the file open happens, then the
    // loop starts. A stop arriving anywhere in between must still take effect.
    const uint32_t ticket = transport.begin();
    transport.stop();
    assert(transport.cancelled(ticket));
}

static void stop_after_open_wins() {
    Transport transport;
    const uint32_t ticket = transport.begin();
    // The old code cleared its stop flag at exactly this point.
    assert(!transport.cancelled(ticket));
    transport.stop();
    assert(transport.cancelled(ticket));
}

static void newer_play_supersedes_the_old_one() {
    Transport transport;
    const uint32_t first = transport.begin();
    const uint32_t second = transport.begin();
    assert(transport.cancelled(first));
    assert(!transport.cancelled(second));
}

static void pause_survives_and_resumes() {
    Transport transport;
    const uint32_t ticket = transport.begin();
    assert(!transport.paused());
    transport.pause();
    assert(transport.paused());
    // Pausing must not end the item, so the ticket stays valid.
    assert(!transport.cancelled(ticket));
    transport.resume();
    assert(!transport.paused());
    assert(!transport.cancelled(ticket));
}

static void stop_clears_pause() {
    Transport transport;
    const uint32_t ticket = transport.begin();
    transport.pause();
    transport.stop();
    assert(!transport.paused());
    assert(transport.cancelled(ticket));
}

static void seek_is_consumed_once() {
    Transport transport;
    assert(!transport.seek_pending());
    transport.seek(90);
    assert(transport.seek_pending());
    assert(transport.take_seek() == 90);
    // A consumed seek must not be applied again on the next loop iteration.
    assert(!transport.seek_pending());
    assert(transport.take_seek() == Transport::kNoSeek);
}

static void latest_seek_wins() {
    Transport transport;
    transport.seek(30);
    transport.seek(120);
    assert(transport.take_seek() == 120);
}

static void replacement_clears_old_seek() {
    Transport transport;
    transport.begin();
    transport.seek(40);
    transport.pause();
    transport.begin();
    assert(!transport.paused());
    assert(transport.take_seek() == Transport::kNoSeek);
    transport.seek(20);
    transport.stop();
    assert(transport.take_seek() == Transport::kNoSeek);
}

static void seek_clamps_to_length() {
    assert(clamp_seek_seconds(30, 100) == 30);
    assert(clamp_seek_seconds(100, 100) == 100);
    assert(clamp_seek_seconds(180, 100) == 100);
    // An unknown length (streamed or still being measured) passes through.
    assert(clamp_seek_seconds(180, 0) == 180);
}

static void position_reports_what_was_set() {
    Transport transport;
    transport.set_position(42, 100);
    assert(transport.elapsed() == 42);
    assert(transport.total() == 100);
}

int main() {
    stop_before_open_wins();
    stop_after_open_wins();
    newer_play_supersedes_the_old_one();
    pause_survives_and_resumes();
    stop_clears_pause();
    seek_is_consumed_once();
    latest_seek_wins();
    replacement_clears_old_seek();
    seek_clamps_to_length();
    position_reports_what_was_set();
    std::puts("Playback transport stop, pause, seek and supersede tests passed");
    return 0;
}
