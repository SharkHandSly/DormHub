#include <cassert>
#include <set>
#include <string>
// Exercise the actual cache, date rollover and background merge with only the
// platform/network boundary stubbed. No requests leave the test process.
#include "../../components/dormhub_daily/daily.cpp"

static time_t test_now;
extern "C" time_t __wrap_time(time_t* output) {
    if (output) *output = test_now;
    return test_now;
}
static void reboot() {
    using namespace dormhub::daily;
    heap_caps_free(s_quotes);
    s_quotes = nullptr;
    s_mutex = nullptr;
    s_content = {};
    s_quote_day = s_online_day = 0;
    s_next_attempt_us = 0;
    s_running = false;
    s_refresh_requested = false;
    s_generation = 0;
    assert(initialize(test_now) == ESP_OK);
}
static void run_pending() {
    assert(test_pending_task);
    auto task = test_pending_task;
    test_pending_task = nullptr;
    task(nullptr);
}
int main() {
    using namespace dormhub::daily;
    setenv("TZ", "CST-8", 1);
    tzset();
    std::tm date{};
    date.tm_year = 126;
    date.tm_mon = 11;
    date.tm_mday = 30;
    date.tm_hour = 23;
    test_now = mktime(&date);
    assert(initialize(test_now) == ESP_OK);
    tick(test_now, true);
    run_pending();
    assert(s_content.online);
    assert(std::strcmp(s_content.quote, "cached-1") == 0);
    assert(s_quotes->count == 30);
    assert(test_quote_requests == 31);
    reboot();
    assert(s_quotes->count == 30);
    assert(std::strcmp(s_content.quote, "cached-1") == 0);
    tick(test_now, true);
    assert(!test_pending_task);

    test_now += 24 * 60 * 60;
    tick(test_now, false);
    assert(std::strcmp(s_content.quote, "cached-2") == 0);
    assert(s_quotes->count == 29);
    assert(!test_pending_task);
    // A failed translation must not replace today's already-selected quote.
    test_translation = false;
    tick(test_now, true);
    run_pending();
    assert(!s_content.online);
    assert(std::strcmp(s_content.quote, "cached-2") == 0);
    assert(test_quote_requests == 31);
    reboot();
    assert(s_quote_day == day_key(test_now));
    assert(s_quotes->count == 29);
    test_translation = true;
    tick(test_now, true);
    run_pending();
    assert(s_content.online);
    assert(test_quote_requests == 31);

    // Rotation survives year boundaries, downtime and same-day reboots.
    test_now += 3 * 24 * 60 * 60;
    reboot();
    assert(std::strcmp(s_content.quote, "cached-3") == 0);
    assert(s_quotes->count == 28);
    std::set<std::string> seen;
    for (int i = 0; i < 28; ++i) {
        test_now += 24 * 60 * 60;
        tick(test_now, false);
        assert(seen.insert(s_content.quote).second);
        assert(s_quotes->count == static_cast<size_t>(27 - i));
        reboot();
        assert(s_quotes->count == static_cast<size_t>(27 - i));
    }
    test_now += 24 * 60 * 60;
    tick(test_now, false);
    const std::string offline_quote = s_content.quote;
    const std::string offline_english = s_content.english;
    test_now += 24 * 60 * 60;
    tick(test_now, false);
    assert(offline_quote != s_content.quote);
    assert(offline_english != s_content.english);

    // An old response completing after rollover must not overwrite the new day.
    test_uptime += kRetryDelayUs;
    tick(test_now, true);
    test_during_request = [] {
        test_now += 24 * 60 * 60;
        dormhub::daily::tick(test_now, false);
    };
    run_pending();
    assert(s_content.day_key == day_key(test_now));
    assert(s_quote_day == 0);
    assert(!s_content.online);
    assert(s_quotes->count == 30);
    reboot();
    assert(s_content.day_key == day_key(test_now));
    assert(s_quotes->count == 30);

    // Recover the larger queue from the backup when the main file is corrupt.
    assert(std::rename(kCachePath, "/flash/config/daily.json.bak") == 0);
    FILE* file = std::fopen(kCachePath, "wb");
    assert(file);
    std::fputs("{broken", file);
    std::fclose(file);
    reboot();
    assert(s_quotes->count == 30);

    // Schema 1 still loads today's content without inventing a queue.
    file = std::fopen(kCachePath, "wb");
    assert(file);
    std::fprintf(file, "{\"schema\":1,\"day\":%d,\"online\":true,"
                      "\"quote\":\"legacy\",\"poem\":\"poem\",\"english\":\"english\"}", day_key(test_now));
    std::fclose(file);
    reboot();
    assert(std::strcmp(s_content.quote, "legacy") == 0);
    assert(s_quotes->count == 0);

    // A full cache with long quotes exceeds the old 8 KiB reader limit.
    for (unsigned i = 0; i < QuoteQueue::kCapacity; ++i) {
        Quote quote{};
        std::memset(quote.text, 'x', sizeof(quote.text) - 1);
        quote.text[0] = static_cast<char>('A' + i);
        std::memset(quote.source, 's', sizeof(quote.source) - 1);
        assert(s_quotes->add(quote, s_content.quote));
    }
    assert(write_cache(s_content));
    file = std::fopen(kCachePath, "rb");
    assert(file);
    struct stat status{};
    assert(fstat(fileno(file), &status) == 0 && status.st_size > 8192);
    std::fclose(file);
    reboot();
    assert(s_quotes->count == 30);
    assert(std::strlen(s_quotes->entries[29].text) == 191);

    // Refill at seven remaining, preserve the queue on network failure, and
    // enforce the retry interval even when today's other feeds already succeeded.
    s_quotes->count = kRefillThreshold;
    test_network = false;
    tick(test_now, true);
    run_pending();
    assert(s_quotes->count == 7);
    tick(test_now, true);
    assert(!test_pending_task);
    test_network = true;
    test_uptime += kRetryDelayUs;
    tick(test_now, true);
    run_pending();
    assert(s_quotes->count == 30);
    assert(std::strcmp(s_content.quote, "legacy") == 0);
    request_refresh();
    tick(test_now, true);
    run_pending();
    assert(s_quotes->count == 29);
    assert(std::strcmp(s_content.quote, "legacy") != 0);

    // Offline refresh selects and persists the next cached quote immediately.
    const std::string before_manual = s_content.quote;
    request_refresh();
    tick(test_now, false);
    assert(!test_pending_task);
    assert(before_manual != s_content.quote);
    const std::string manual_quote = s_content.quote;
    reboot();
    assert(manual_quote == s_content.quote);

    // An in-flight response must not overwrite a newer manual selection.
    tick(test_now, true);
    test_during_request = [] {
        dormhub::daily::request_refresh();
        dormhub::daily::tick(test_now, false);
    };
    const std::string expected_quote = s_quotes->entries[0].text;
    run_pending();
    assert(expected_quote == s_content.quote);
    assert(s_next_attempt_us == 0);

    // Exhausted cache still changes on every offline manual refresh.
    s_quotes->count = 0;
    for (int i = 0; i < 14; ++i) {
        const std::string before = s_content.quote;
        request_refresh();
        tick(test_now, false);
        assert(before != s_content.quote);
    }
    date = {};
    date.tm_year = 126;
    date.tm_mon = 11;
    date.tm_mday = 31;
    date.tm_hour = 23;
    date.tm_min = 59;
    date.tm_sec = 59;
    test_now = mktime(&date);
    tick(test_now, false);
    const std::string year_end = s_content.quote;
    ++test_now;
    tick(test_now, false);
    assert(year_end != s_content.quote);
    heap_caps_free(s_quotes);
    std::puts("Daily rollover, offline rotation, restart, retry and cache recovery tests passed");
}
