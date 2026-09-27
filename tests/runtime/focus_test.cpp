#include <cassert>
#include <cstdio>
#include <cstring>
#include <unistd.h>
#include "dormhub/model.hpp"
#include "dormhub/quote_queue.hpp"
#include "nvs.h"

int main() {
    using namespace dormhub;
    auto& model = Model::instance();
    assert(model.initialize() == ESP_OK);
    assert(model.state().focus.status == FocusStatus::kIdle);
    assert(model.configure_focus(25, 5, "test") == ESP_OK);
    assert(model.toggle_focus() == ESP_OK);
    model.tick_focus(123, 2026257);
    assert(model.save() == ESP_OK);
    const auto checkpoint = model.state().focus;
    assert(model.initialize() == ESP_OK);
    assert(model.state().focus.status == FocusStatus::kPaused);
    assert(model.state().focus.paused_phase == FocusStatus::kRunning);
    model.tick_focus(3600, 2026257);
    assert(model.state().focus.remaining_seconds == checkpoint.remaining_seconds);
    assert(model.state().focus.today_focus_seconds == checkpoint.today_focus_seconds);
    assert(std::strcmp(model.state().focus.subject, "test") == 0);
    assert(model.initialize() == ESP_OK);  // a second reboot stays paused
    assert(model.toggle_focus() == ESP_OK);
    model.tick_focus(checkpoint.remaining_seconds, 2026257);
    assert(model.state().focus.status == FocusStatus::kBreak);
    model.tick_focus(10, 2026257);
    assert(model.save() == ESP_OK);
    assert(model.initialize() == ESP_OK);
    assert(model.state().focus.status == FocusStatus::kPaused);
    assert(model.state().focus.paused_phase == FocusStatus::kBreak);
    assert(model.state().focus.remaining_seconds == 290);
    assert(model.state().focus.completed_cycles == 1);
    assert(model.toggle_focus() == ESP_OK);
    assert(model.state().focus.status == FocusStatus::kBreak);

    for (const char* recovery : {"/flash/config/state-v3.bin.tmp", "/flash/config/state-v3.bin.bak"}) {
        assert(model.save() == ESP_OK);
        assert(std::rename("/flash/config/state-v3.bin", recovery) == 0);
        assert(model.initialize() == ESP_OK);
        assert(model.state().focus.status == FocusStatus::kPaused);
        assert(model.state().focus.paused_phase == FocusStatus::kBreak);
        assert(model.toggle_focus() == ESP_OK);
    }
    // The current NVS migration path has the same boot semantics.
    const auto& saved = model.state();
    const auto* bytes = reinterpret_cast<const unsigned char*>(&saved);
    test_nvs_blob.assign(bytes, bytes + sizeof(saved));
    assert(unlink("/flash/config/state-v3.bin") == 0);
    assert(model.initialize() == ESP_OK);
    assert(model.state().focus.status == FocusStatus::kPaused);
    assert(model.state().focus.paused_phase == FocusStatus::kBreak);
    assert(model.stop_focus() == ESP_OK);
    assert(model.initialize() == ESP_OK);
    assert(model.state().focus.status == FocusStatus::kIdle);

    daily::QuoteQueue queue{};
    daily::Quote quote{};
    assert(!queue.take(quote));
    for (unsigned i = 0; i < 30; ++i) {
        std::snprintf(quote.text, sizeof(quote.text), "quote-%u", i);
        assert(queue.add(quote, "current"));
        assert(!queue.add(quote, "current"));
    }
    std::strcpy(quote.text, "overflow");
    assert(!queue.add(quote, "current"));
    for (unsigned i = 0; i < 30; ++i) {
        assert(queue.take(quote));
        char expected[32];
        std::snprintf(expected, sizeof(expected), "quote-%u", i);
        assert(std::strcmp(quote.text, expected) == 0);
    }
    assert(!queue.take(quote));
    assert(!queue.add(quote, quote.text));
    assert(queue.add(quote, "different"));
    std::puts("Focus restart/recovery and 30-quote queue tests passed");
}
