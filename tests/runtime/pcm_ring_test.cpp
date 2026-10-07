// SPDX-License-Identifier: Apache-2.0
#include "dormhub/pcm_ring.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>

int main() {
    using dormhub::audio::PcmRing;
    // Heap placement models the production object's entire PSRAM allocation.
    auto ring = std::make_unique<PcmRing>();
    assert(ring->front() == nullptr && ring->count() == 0);
    assert(ring->queued_frames() == 0 && !ring->pop());
    ring->reset(7);
    std::array<uint8_t, PcmRing::kMaxBytes + 1> data{};
    assert(!ring->push(nullptr, 4, 1, 1, 7));
    assert(!ring->push(data.data(), 0, 1, 1, 7));
    assert(!ring->push(data.data(), 4, 0, 1, 7));
    assert(!ring->push(data.data(), data.size(), 1152, 1152, 7));
    assert(!ring->push(data.data(), 4, 1, 1, 6));
    assert(ring->count() == 0 && ring->queued_frames() == 0);

    uint64_t queued = 0;
    for (uint32_t i = 0; i < PcmRing::kCapacity; ++i) {
        std::fill(data.begin(), data.end(), static_cast<uint8_t>(i));
        const uint32_t frames = i == 31 ? 17 : 1152;
        const size_t bytes = frames * 4;
        queued += frames;
        assert(ring->push(data.data(), bytes, frames, queued, 7));
    }
    assert(ring->count() == 32 && ring->queued_frames() == queued);
    const auto *leased = ring->front();
    const auto lease_copy = *leased;
    std::fill(data.begin(), data.end(), 0xfe);
    assert(!ring->push(data.data(), 4608, 1152, queued + 1152, 7));
    assert(ring->front() == leased &&
           std::memcmp(leased->data, lease_copy.data, leased->bytes) == 0);
    assert(leased->frames == 1152 && leased->end_frame == 1152);
    for (uint32_t i = 0; i < 32; ++i) {
        const auto *slot = ring->front();
        assert(slot != nullptr && slot->epoch == 7);
        assert(slot->frames == (i == 31 ? 17U : 1152U));
        assert(slot->bytes == slot->frames * 4);
        assert(std::all_of(slot->data, slot->data + slot->bytes,
                           [i](uint8_t byte) { return byte == i; }));
        queued -= slot->frames;
        assert(ring->pop() && ring->queued_frames() == queued);
    }
    assert(ring->front() == nullptr && !ring->pop());

    // Wrap both indices repeatedly while retaining a head lease and FIFO order.
    for (uint64_t turn = 0; turn < 257; ++turn) {
        assert(ring->push(data.data(), 4, 1, turn, 7));
        const auto *front = ring->front();
        const auto first = *front;
        for (uint32_t i = 1; i < 32; ++i) {
            data[0] = static_cast<uint8_t>(i);
            assert(ring->push(data.data(), 2, 1, turn + i, 7));
            assert(ring->front() == front);
            assert(front->end_frame == first.end_frame);
            assert(std::memcmp(front->data, first.data, front->bytes) == 0);
        }
        assert(!ring->push(data.data(), 2, 1, 9999, 7));
        for (uint32_t i = 0; i < 32; ++i) {
            assert(ring->front()->end_frame == turn + i);
            assert(ring->pop());
        }
    }

    // A nonzero head and partial occupancy force the producer tail to wrap
    // while the consumer still owns the first occupied slot.
    ring->reset(7);
    for (uint32_t i = 0; i < 25; ++i) {
        data[0] = static_cast<uint8_t>(i);
        assert(ring->push(data.data(), 2, i + 1, i, 7));
    }
    for (uint32_t i = 0; i < 19; ++i) {
        assert(ring->front()->end_frame == i);
        assert(ring->pop());
    }
    leased = ring->front();
    assert(leased->end_frame == 19 && leased->data[0] == 19);
    for (uint32_t i = 25; i < 51; ++i) {
        data[0] = static_cast<uint8_t>(i);
        assert(ring->push(data.data(), 2, i + 1, i, 7));
        assert(ring->front() == leased && leased->data[0] == 19);
    }
    assert(ring->count() == 32 && !ring->push(data.data(), 2, 1, 51, 7));
    for (uint32_t i = 19; i < 51; ++i) {
        assert(ring->front()->end_frame == i && ring->front()->frames == i + 1);
        assert(ring->front()->data[0] == i);
        assert(ring->pop());
    }
    assert(ring->queued_frames() == 0);

    // Seek/reset hides queued old-epoch audio; an old producer cannot refill it.
    assert(ring->push(data.data(), 4608, 1152, UINT64_C(0xffffffffffffff00), 7));
    ring->reset(8);
    assert(ring->epoch() == 8 && ring->count() == 0);
    assert(ring->front() == nullptr && ring->queued_frames() == 0);
    assert(!ring->push(data.data(), 4608, 1152, 1152, 7));
    assert(ring->push(data.data(), 34, 17, 17, 8)); // Mono partial final block.
    assert(ring->front()->bytes == 34 && ring->front()->frames == 17);
    assert(ring->front()->end_frame == 17 && ring->front()->epoch == 8);
    assert(ring->queued_frames() == 17 && ring->pop());
    std::printf("PCM ring passed: 32-slot full/wrap/head lease/epoch/partial "
                "blocks; whole object %zu bytes\n", sizeof(PcmRing));
}
