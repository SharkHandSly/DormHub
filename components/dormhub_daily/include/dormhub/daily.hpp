#pragma once

#include <cstdint>
#include <ctime>

#include "esp_err.h"

namespace dormhub::daily {

struct Content {
    int32_t day_key;
    int64_t updated_epoch;
    bool online;
    char quote[192];
    char quote_source[96];
    char poem_title[80];
    char poem_author[80];
    char poem[448];
    char english[320];
    char english_author[96];
    char translation[512];
    char poetry_token[128];
};

esp_err_t initialize(time_t now);
void tick(time_t now, bool internet_available);
void request_refresh();
bool refreshing();
void current(Content& output);
esp_err_t export_json(char** output);
void free_json(char* output);

}  // namespace dormhub::daily
