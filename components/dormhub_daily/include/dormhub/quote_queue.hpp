#pragma once

#include <cstddef>
#include <cstring>

namespace dormhub::daily {

struct Quote {
    char text[192];
    char source[96];
};

// Upcoming daily quotes, persisted together with today's content. A date change
// consumes one entry, regardless of how many days the device was powered off.
struct QuoteQueue {
    static constexpr size_t kCapacity = 30;
    Quote entries[kCapacity]{};
    size_t count = 0;

    bool add(const Quote& quote, const char* current) {
        if (count == kCapacity || quote.text[0] == '\0' ||
            std::strcmp(quote.text, current) == 0) return false;
        for (size_t i = 0; i < count; ++i) {
            if (std::strcmp(entries[i].text, quote.text) == 0) return false;
        }
        entries[count++] = quote;
        return true;
    }

    bool take(Quote& quote) {
        if (count == 0) return false;
        quote = entries[0];
        --count;
        std::memmove(entries, entries + 1, count * sizeof(Quote));
        entries[count] = {};
        return true;
    }
};

}  // namespace dormhub::daily
