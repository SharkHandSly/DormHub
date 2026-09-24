#include "dormhub/daily.hpp"
#include "dormhub/quote_queue.hpp"

#include <new>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "dormhub/event.hpp"
#include "dormhub/event_bus.hpp"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"

namespace dormhub::daily {
namespace {

constexpr char kTag[] = "daily";
constexpr char kCachePath[] = "/flash/config/daily.json";
// MyMemory can include several translation-memory matches after the primary
// result. Keep the response in PSRAM so a complete JSON document is parsed
// without consuming scarce internal DMA memory.
constexpr size_t kResponseBytes = 16 * 1024;
constexpr size_t kCacheBytes = 32 * 1024;
constexpr size_t kRefillThreshold = 7;
constexpr int64_t kRetryDelayUs = 30LL * 60LL * 1000000LL;

struct PoemSeed {
    const char* title;
    const char* author;
    const char* text;
};

constexpr PoemSeed kPoems[]{
    {"劝学（节选）", "荀子", "故木受绳则直，金就砺则利，君子博学而日参省乎己，则知明而行无过矣。"},
    {"师说（节选）", "韩愈", "古之学者必有师。师者，所以传道受业解惑也。人非生而知之者，孰能无惑？"},
    {"赤壁赋（节选）", "苏轼", "寄蜉蝣于天地，渺沧海之一粟。哀吾生之须臾，羡长江之无穷。"},
    {"蜀道难（节选）", "李白", "蜀道之难，难于上青天，使人听此凋朱颜！连峰去天不盈尺，枯松倒挂倚绝壁。"},
    {"登高", "杜甫", "无边落木萧萧下，不尽长江滚滚来。万里悲秋常作客，百年多病独登台。"},
    {"琵琶行（节选）", "白居易", "同是天涯沦落人，相逢何必曾相识。我从去年辞帝京，谪居卧病浔阳城。"},
    {"锦瑟", "李商隐", "庄生晓梦迷蝴蝶，望帝春心托杜鹃。沧海月明珠有泪，蓝田日暖玉生烟。"},
    {"念奴娇·赤壁怀古", "苏轼", "大江东去，浪淘尽，千古风流人物。故垒西边，人道是，三国周郎赤壁。"},
    {"永遇乐·京口北固亭怀古", "辛弃疾", "千古江山，英雄无觅孙仲谋处。舞榭歌台，风流总被雨打风吹去。"},
    {"短歌行", "曹操", "山不厌高，海不厌深。周公吐哺，天下归心。"},
    {"梦游天姥吟留别", "李白", "安能摧眉折腰事权贵，使我不得开心颜？"},
    {"归园田居（其一）", "陶渊明", "久在樊笼里，复得返自然。"},
};

struct DailySeed {
    const char* quote;
    const char* english;
    const char* translation;
};

constexpr DailySeed kDailySeeds[]{
    {"日日行，不怕千万里；常常做，不怕千万事。", "Small steps each day lead to lasting progress.", "每天迈出一小步，进步就会持续。"},
    {"不积跬步，无以至千里。", "Every long journey begins with one small step.", "每一段长路，都从一小步开始。"},
    {"学而时习之，不亦说乎？", "Practice turns what you learn into what you can do.", "练习让学到的知识变成自己的能力。"},
    {"温故而知新，可以为师矣。", "Review old lessons and discover something new.", "回顾旧知识，也能发现新收获。"},
    {"千里之行，始于足下。", "Begin where you are, with what you have.", "从当下出发，用已有的条件开始。"},
    {"博学之，审问之，慎思之，明辨之，笃行之。", "Ask carefully, think clearly, and put learning into action.", "认真提问，清楚思考，把所学付诸行动。"},
    {"知之为知之，不知为不知，是知也。", "Knowing what you do not know is a kind of wisdom.", "知道自己还有什么不懂，也是一种智慧。"},
    {"锲而不舍，金石可镂。", "Patient effort makes difficult things possible.", "耐心努力，让困难的事情成为可能。"},
    {"纸上得来终觉浅，绝知此事要躬行。", "Understanding grows when you try things for yourself.", "亲手尝试，才能加深理解。"},
    {"读书破万卷，下笔如有神。", "Read widely, and give your own ideas room to grow.", "广泛阅读，让自己的想法逐渐成长。"},
    {"少壮不努力，老大徒伤悲。", "Make good use of the time you have today.", "好好利用今天拥有的时间。"},
    {"欲穷千里目，更上一层楼。", "Take one more step to see a little further.", "再向前一步，就能看得更远一些。"},
};

StaticSemaphore_t s_mutex_storage{};
SemaphoreHandle_t s_mutex;
Content s_content{};
QuoteQueue* s_quotes;
int32_t s_quote_day;
bool s_running;
int32_t s_online_day;
int64_t s_next_attempt_us;
bool s_refresh_requested;
uint32_t s_generation;

int32_t day_key(time_t now) {
    std::tm local{};
    localtime_r(&now, &local);
    return (local.tm_year + 1900) * 1000 + local.tm_yday;
}

size_t seed_index(time_t now, size_t count) {
    std::tm local{};
    localtime_r(&now, &local);
    const int64_t years = local.tm_year + 1899;
    // Consecutive calendar days remain consecutive across year/leap boundaries.
    const int64_t ordinal = years * 365 + years / 4 - years / 100 + years / 400 + local.tm_yday;
    return static_cast<size_t>(ordinal) % count;
}

void set_fallback(Content& content, time_t now) {
    const int32_t key = day_key(now);
    const size_t index = seed_index(now, sizeof(kPoems) / sizeof(kPoems[0]));
    const PoemSeed& poem = kPoems[index];
    content.day_key = key;
    content.updated_epoch = now;
    content.online = false;
    const DailySeed& seed = kDailySeeds[seed_index(now, sizeof(kDailySeeds) / sizeof(kDailySeeds[0]))];
    std::snprintf(content.quote, sizeof(content.quote), "%s", seed.quote);
    std::snprintf(content.quote_source, sizeof(content.quote_source), "%s", "离线精选");
    std::snprintf(content.poem_title, sizeof(content.poem_title), "%s", poem.title);
    std::snprintf(content.poem_author, sizeof(content.poem_author), "%s", poem.author);
    std::snprintf(content.poem, sizeof(content.poem), "%s", poem.text);
    std::snprintf(content.english, sizeof(content.english), "%s", seed.english);
    std::snprintf(content.english_author, sizeof(content.english_author), "%s", "离线精选");
    std::snprintf(content.translation, sizeof(content.translation), "%s", seed.translation);
}

bool write_cache(const Content& content) {
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) return false;
    cJSON_AddNumberToObject(root, "schema", 2);
    cJSON_AddBoolToObject(root, "quote_ready", s_quote_day == content.day_key);
    cJSON* quotes = cJSON_AddArrayToObject(root, "quote_queue");
    if (quotes == nullptr) { cJSON_Delete(root); return false; }
    for (size_t i = 0; i < s_quotes->count; ++i) {
        cJSON* item = cJSON_CreateObject();
        if (item == nullptr) { cJSON_Delete(root); return false; }
        cJSON_AddItemToArray(quotes, item);
        if (cJSON_AddStringToObject(item, "text", s_quotes->entries[i].text) == nullptr ||
            cJSON_AddStringToObject(item, "source", s_quotes->entries[i].source) == nullptr) {
            cJSON_Delete(root);
            return false;
        }
    }
    cJSON_AddNumberToObject(root, "day", content.day_key);
    cJSON_AddNumberToObject(root, "updated", static_cast<double>(content.updated_epoch));
    cJSON_AddBoolToObject(root, "online", content.online);
    cJSON_AddStringToObject(root, "quote", content.quote);
    cJSON_AddStringToObject(root, "quote_source", content.quote_source);
    cJSON_AddStringToObject(root, "poem_title", content.poem_title);
    cJSON_AddStringToObject(root, "poem_author", content.poem_author);
    cJSON_AddStringToObject(root, "poem", content.poem);
    cJSON_AddStringToObject(root, "english", content.english);
    cJSON_AddStringToObject(root, "english_author", content.english_author);
    cJSON_AddStringToObject(root, "translation", content.translation);
    cJSON_AddStringToObject(root, "poetry_token", content.poetry_token);
    char* json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == nullptr) return false;
    constexpr char temporary[] = "/flash/config/daily.json.tmp";
    constexpr char backup[] = "/flash/config/daily.json.bak";
    FILE* file = std::fopen(temporary, "wb");
    bool ok = file != nullptr;
    if (ok) ok = std::fwrite(json, 1, std::strlen(json), file) == std::strlen(json);
    if (ok) ok = std::fflush(file) == 0;
    if (file != nullptr && std::fclose(file) != 0) ok = false;
    cJSON_free(json);
    if (!ok) {
        (void)unlink(temporary);
        return false;
    }
    (void)unlink(backup);
    const bool had_cache = rename(kCachePath, backup) == 0;
    if (rename(temporary, kCachePath) != 0) {
        if (had_cache) (void)rename(backup, kCachePath);
        (void)unlink(temporary);
        return false;
    }
    if (had_cache) (void)unlink(backup);
    return true;
}

void read_string(const cJSON* root, const char* key, char* output, size_t capacity) {
    const cJSON* value = cJSON_GetObjectItemCaseSensitive(root, key);
    if (cJSON_IsString(value) && value->valuestring != nullptr)
        std::snprintf(output, capacity, "%s", value->valuestring);
}

bool load_cache(Content& content, const char* path) {
    FILE* file = std::fopen(path, "rb");
    if (file == nullptr) return false;
    struct stat status{};
    if (fstat(fileno(file), &status) != 0 || status.st_size <= 0 || static_cast<size_t>(status.st_size) > kCacheBytes) {
        std::fclose(file);
        return false;
    }
    char* buffer = static_cast<char*>(std::malloc(static_cast<size_t>(status.st_size) + 1));
    if (buffer == nullptr) { std::fclose(file); return false; }
    const size_t length = std::fread(buffer, 1, static_cast<size_t>(status.st_size), file);
    std::fclose(file);
    buffer[length] = '\0';
    cJSON* root = cJSON_ParseWithLength(buffer, length);
    std::free(buffer);
    if (root == nullptr) return false;
    const cJSON* schema = cJSON_GetObjectItemCaseSensitive(root, "schema");
    const cJSON* day = cJSON_GetObjectItemCaseSensitive(root, "day");
    const cJSON* updated = cJSON_GetObjectItemCaseSensitive(root, "updated");
    const cJSON* online = cJSON_GetObjectItemCaseSensitive(root, "online");
    const bool valid = cJSON_IsNumber(schema) &&
                       (schema->valueint == 1 || schema->valueint == 2) && cJSON_IsNumber(day);
    if (valid) {
        content.day_key = day->valueint;
        content.updated_epoch = cJSON_IsNumber(updated) ? static_cast<int64_t>(updated->valuedouble) : 0;
        content.online = cJSON_IsTrue(online);
        read_string(root, "quote", content.quote, sizeof(content.quote));
        read_string(root, "quote_source", content.quote_source, sizeof(content.quote_source));
        read_string(root, "poem_title", content.poem_title, sizeof(content.poem_title));
        read_string(root, "poem_author", content.poem_author, sizeof(content.poem_author));
        read_string(root, "poem", content.poem, sizeof(content.poem));
        read_string(root, "english", content.english, sizeof(content.english));
        read_string(root, "english_author", content.english_author, sizeof(content.english_author));
        read_string(root, "translation", content.translation, sizeof(content.translation));
        read_string(root, "poetry_token", content.poetry_token, sizeof(content.poetry_token));
    }
    const bool complete = valid && content.quote[0] != '\0' && content.poem[0] != '\0' &&
                          content.english[0] != '\0';
    if (complete) {
        s_quote_day = (schema->valueint == 1 ? content.online :
            cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "quote_ready"))) ? content.day_key : 0;
        s_quotes->count = 0;
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(root, "quote_queue")) {
            Quote quote{};
            const cJSON* value = cJSON_GetObjectItemCaseSensitive(item, "text");
            const cJSON* source = cJSON_GetObjectItemCaseSensitive(item, "source");
            if (!cJSON_IsString(value) || value->valuestring == nullptr ||
                std::strlen(value->valuestring) >= sizeof(quote.text) ||
                !cJSON_IsString(source) || source->valuestring == nullptr ||
                std::strlen(source->valuestring) >= sizeof(quote.source)) continue;
            read_string(item, "text", quote.text, sizeof(quote.text));
            read_string(item, "source", quote.source, sizeof(quote.source));
            (void)s_quotes->add(quote, content.quote);
        }
    }
    cJSON_Delete(root);
    return complete;
}

struct HttpBuffer {
    char* data;
    size_t length;
    size_t capacity;
};

esp_err_t http_event(esp_http_client_event_t* event) {
    auto* buffer = static_cast<HttpBuffer*>(event->user_data);
    if (event->event_id != HTTP_EVENT_ON_DATA || buffer == nullptr || event->data_len <= 0)
        return ESP_OK;
    const size_t available = buffer->capacity - buffer->length - 1;
    const size_t amount = static_cast<size_t>(event->data_len) < available
                              ? static_cast<size_t>(event->data_len) : available;
    if (amount > 0) {
        std::memcpy(buffer->data + buffer->length, event->data, amount);
        buffer->length += amount;
        buffer->data[buffer->length] = '\0';
    }
    return amount == static_cast<size_t>(event->data_len) ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

bool get_json(const char* url, const char* token, cJSON** output) {
    char* response = static_cast<char*>(heap_caps_malloc(kResponseBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (response == nullptr) return false;
    response[0] = '\0';
    HttpBuffer buffer{response, 0, kResponseBytes};
    esp_http_client_config_t config{};
    config.url = url;
    config.event_handler = http_event;
    config.user_data = &buffer;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.timeout_ms = 10000;
    config.buffer_size = 1024;
    config.buffer_size_tx = 512;
    config.keep_alive_enable = false;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == nullptr) { heap_caps_free(response); return false; }
    (void)esp_http_client_set_header(client, "Accept", "application/json");
    (void)esp_http_client_set_header(client, "User-Agent", "DormHub/0.3 ESP32-S3");
    if (token != nullptr && token[0] != '\0')
        (void)esp_http_client_set_header(client, "X-User-Token", token);
    const esp_err_t result = esp_http_client_perform(client);
    const int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    bool ok = result == ESP_OK && status >= 200 && status < 300 && buffer.length > 0;
    *output = ok ? cJSON_ParseWithLength(response, buffer.length) : nullptr;
    ok = ok && *output != nullptr;
    if (!ok) ESP_LOGW(kTag, "GET failed status=%d error=%s", status, esp_err_to_name(result));
    heap_caps_free(response);
    return ok;
}

bool json_string(const cJSON* object, const char* key, const char** output) {
    const cJSON* value = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsString(value) || value->valuestring == nullptr || value->valuestring[0] == '\0')
        return false;
    *output = value->valuestring;
    return true;
}

bool fetch_quote(Quote& content) {
    cJSON* root = nullptr;
    if (!get_json("https://v1.hitokoto.cn/?c=d&c=k&encode=json&charset=utf-8&max_length=42",
                  nullptr, &root)) return false;
    const char* quote = nullptr;
    const char* source = nullptr;
    const bool ok = json_string(root, "hitokoto", &quote) &&
                    std::strlen(quote) < sizeof(content.text);
    (void)json_string(root, "from", &source);
    if (ok) {
        std::snprintf(content.text, sizeof(content.text), "%s", quote);
        std::snprintf(content.source, sizeof(content.source), "一言 · %s",
                      source == nullptr ? "佚名" : source);
    }
    cJSON_Delete(root);
    return ok;
}

bool high_school_title(const char* title) {
    constexpr const char* titles[]{"劝学", "师说", "逍遥游", "赤壁赋", "氓", "离骚", "蜀道难",
        "登高", "琵琶行", "锦瑟", "短歌行", "归园田居", "梦游天姥吟留别", "将进酒",
        "念奴娇", "永遇乐", "虞美人", "蜀相", "陈情表", "兰亭集序"};
    for (const char* candidate : titles) {
        if (std::strstr(title, candidate) != nullptr) return true;
    }
    return false;
}

bool ensure_poetry_token(Content& content) {
    if (content.poetry_token[0] != '\0') return true;
    cJSON* root = nullptr;
    if (!get_json("https://v2.jinrishici.com/token", nullptr, &root)) return false;
    const char* token = nullptr;
    const bool ok = json_string(root, "data", &token);
    if (ok) std::snprintf(content.poetry_token, sizeof(content.poetry_token), "%s", token);
    cJSON_Delete(root);
    return ok;
}

bool fetch_poem(Content& content) {
    if (!ensure_poetry_token(content)) return false;
    cJSON* root = nullptr;
    if (!get_json("https://v2.jinrishici.com/sentence", content.poetry_token, &root)) return false;
    const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
    const cJSON* origin = cJSON_IsObject(data) ? cJSON_GetObjectItemCaseSensitive(data, "origin") : nullptr;
    const char* title = nullptr;
    const char* author = nullptr;
    const bool accepted = cJSON_IsObject(origin) && json_string(origin, "title", &title) &&
                          high_school_title(title);
    if (accepted) {
        (void)json_string(origin, "author", &author);
        const cJSON* lines = cJSON_GetObjectItemCaseSensitive(origin, "content");
        char poem[sizeof(content.poem)]{};
        size_t used = 0;
        const cJSON* line = nullptr;
        cJSON_ArrayForEach(line, lines) {
            if (!cJSON_IsString(line) || line->valuestring == nullptr) continue;
            const int written = std::snprintf(poem + used, sizeof(poem) - used, "%s%s",
                                              used == 0 ? "" : " ", line->valuestring);
            if (written <= 0 || static_cast<size_t>(written) >= sizeof(poem) - used) break;
            used += static_cast<size_t>(written);
        }
        if (used > 0) {
            std::snprintf(content.poem_title, sizeof(content.poem_title), "%s", title);
            std::snprintf(content.poem_author, sizeof(content.poem_author), "高中篇目 · %s",
                          author == nullptr ? "佚名" : author);
            std::snprintf(content.poem, sizeof(content.poem), "%s", poem);
        }
    }
    cJSON_Delete(root);
    return accepted;
}

void url_encode(const char* input, char* output, size_t capacity) {
    constexpr char hex[] = "0123456789ABCDEF";
    size_t used = 0;
    for (const unsigned char* cursor = reinterpret_cast<const unsigned char*>(input);
         *cursor != 0 && used + 1 < capacity; ++cursor) {
        const unsigned char value = *cursor;
        if ((value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
            (value >= '0' && value <= '9') || value == '-' || value == '_' || value == '.' || value == '~') {
            output[used++] = static_cast<char>(value);
        } else if (used + 3 < capacity) {
            output[used++] = '%';
            output[used++] = hex[value >> 4];
            output[used++] = hex[value & 0x0f];
        } else {
            break;
        }
    }
    output[used] = '\0';
}

bool fetch_english(Content& content) {
    cJSON* root = nullptr;
    if (!get_json("https://zenquotes.io/api/today", nullptr, &root)) return false;
    const cJSON* item = cJSON_IsArray(root) ? cJSON_GetArrayItem(root, 0) : nullptr;
    const char* quote = nullptr;
    const char* author = nullptr;
    const bool ok = cJSON_IsObject(item) && json_string(item, "q", &quote);
    if (ok) {
        (void)json_string(item, "a", &author);
        std::snprintf(content.english, sizeof(content.english), "%s", quote);
        std::snprintf(content.english_author, sizeof(content.english_author), "%s",
                      author == nullptr ? "Unknown" : author);
    }
    cJSON_Delete(root);
    return ok;
}

bool fetch_translation(Content& content) {
    char encoded[sizeof(content.english) * 3]{};
    char url[1200]{};
    url_encode(content.english, encoded, sizeof(encoded));
    std::snprintf(url, sizeof(url),
                  "https://api.mymemory.translated.net/get?q=%s&langpair=en%%7Czh-CN", encoded);
    cJSON* root = nullptr;
    if (!get_json(url, nullptr, &root)) return false;
    const cJSON* response = cJSON_GetObjectItemCaseSensitive(root, "responseData");
    const char* translated = nullptr;
    const bool ok = cJSON_IsObject(response) && json_string(response, "translatedText", &translated);
    if (ok) std::snprintf(content.translation, sizeof(content.translation), "%s", translated);
    cJSON_Delete(root);
    return ok;
}

void publish_update() {
    Event event{};
    event.type = EventType::kDailyContentUpdated;
    event.source = EventSource::kStorage;
    event.timestamp_us = esp_timer_get_time();
    (void)EventBus::instance().publish(event, 0);
}

void apply_quote(Content& content, const Quote& quote) {
    std::snprintf(content.quote, sizeof(content.quote), "%s", quote.text);
    std::snprintf(content.quote_source, sizeof(content.quote_source), "%s", quote.source);
}

// Called with the mutex held. Rotation is independent of network success.
void rotate_day(time_t now) {
    ++s_generation;
    char token[sizeof(s_content.poetry_token)]{};
    std::snprintf(token, sizeof(token), "%s", s_content.poetry_token);
    set_fallback(s_content, now);
    std::snprintf(s_content.poetry_token, sizeof(s_content.poetry_token), "%s", token);
    Quote quote{};
    s_quote_day = s_quotes->take(quote) ? s_content.day_key : 0;
    if (s_quote_day != 0) apply_quote(s_content, quote);
    s_online_day = 0;
    s_next_attempt_us = 0;
}

void refresh_local_quote(time_t now) {
    ++s_generation;
    Quote quote{};
    s_quote_day = s_quotes->take(quote) ? s_content.day_key : 0;
    if (s_quote_day != 0) {
        apply_quote(s_content, quote);
    } else {
        constexpr size_t count = sizeof(kDailySeeds) / sizeof(kDailySeeds[0]);
        size_t index = seed_index(now, count);
        for (size_t i = 0; i < count; ++i) {
            if (std::strcmp(s_content.quote, kDailySeeds[i].quote) == 0) {
                index = (i + 1) % count;
                break;
            }
        }
        std::snprintf(s_content.quote, sizeof(s_content.quote), "%s", kDailySeeds[index].quote);
        std::snprintf(s_content.quote_source, sizeof(s_content.quote_source), "%s", "离线精选");
    }
    s_content.updated_epoch = now;
    s_content.online = false;
    s_online_day = 0;
    s_next_attempt_us = 0;
}

void refill_quotes() {
    // The existing endpoint returns one random quote per request. Bound the
    // batch, space requests, and stop on network failure or repeated duplicates.
    unsigned duplicates = 0;
    for (size_t attempt = 0; attempt < QuoteQueue::kCapacity + 5; ++attempt) {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        const bool full = s_quotes->count == QuoteQueue::kCapacity;
        xSemaphoreGive(s_mutex);
        if (full) break;
        vTaskDelay(pdMS_TO_TICKS(1000));
        Quote quote{};
        if (!fetch_quote(quote)) break;
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        const bool added = s_quotes->add(quote, s_content.quote);
        xSemaphoreGive(s_mutex);
        duplicates = added ? 0 : duplicates + 1;
        if (duplicates >= 3) break;
    }
}

void refresh_task(void*) {
    Content candidate{};
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    candidate = s_content;
    const uint32_t generation = s_generation;
    bool quote_ok = s_quote_day == candidate.day_key;
    Quote quote{};
    if (!quote_ok && s_quotes->take(quote)) {
        apply_quote(candidate, quote);
        quote_ok = true;
    }
    const bool refill = s_quotes->count <= kRefillThreshold;
    const bool feeds_due = s_online_day != candidate.day_key;
    xSemaphoreGive(s_mutex);
    const Content previous = candidate;
    if (!quote_ok && fetch_quote(quote)) {
        apply_quote(candidate, quote);
        quote_ok = true;
    }
    bool poem_ok = false;
    bool english_ok = !feeds_due;
    bool translation_ok = !feeds_due;
    if (feeds_due) {
        poem_ok = fetch_poem(candidate);
        english_ok = fetch_english(candidate);
        translation_ok = english_ok && fetch_translation(candidate);
        if (english_ok && !translation_ok) {
            std::snprintf(candidate.english, sizeof(candidate.english), "%s", previous.english);
            std::snprintf(candidate.english_author, sizeof(candidate.english_author), "%s",
                          previous.english_author);
            std::snprintf(candidate.translation, sizeof(candidate.translation), "%s",
                          previous.translation);
        }
    }
    time_t now = 0;
    time(&now);
    candidate.updated_epoch = now;
    candidate.online = quote_ok && english_ok && translation_ok;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    // A request can finish after midnight or a clock correction. Never label
    // yesterday's response as today's content or overwrite a rotated cache.
    if (generation == s_generation && candidate.day_key == s_content.day_key &&
        candidate.day_key == day_key(now)) {
        s_content = candidate;
        s_quote_day = quote_ok ? candidate.day_key : 0;
        s_online_day = candidate.online ? candidate.day_key : 0;
    }
    if (!write_cache(s_content)) ESP_LOGW(kTag, "daily cache write failed");
    xSemaphoreGive(s_mutex);
    publish_update();

    // Show today's content before spending time stocking future days.
    if (refill) refill_quotes();
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (refill && !write_cache(s_content)) ESP_LOGW(kTag, "quote queue write failed");
    const size_t cached = s_quotes->count;
    s_next_attempt_us = generation == s_generation && candidate.day_key == s_content.day_key
                            ? esp_timer_get_time() + kRetryDelayUs : 0;
    s_running = false;
    xSemaphoreGive(s_mutex);
    ESP_LOGI(kTag, "daily refresh quote=%s poem=%s english=%s translation=%s cached=%u",
             quote_ok ? "ok" : "fallback", poem_ok ? "api" : "curated",
             english_ok ? "ok" : "fallback", translation_ok ? "ok" : "fallback",
             static_cast<unsigned>(cached));
    publish_update();
    vTaskDeleteWithCaps(nullptr);
}

cJSON* to_json(const Content& content) {
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) return nullptr;
    cJSON_AddNumberToObject(root, "day", content.day_key);
    cJSON_AddNumberToObject(root, "updated", static_cast<double>(content.updated_epoch));
    cJSON_AddBoolToObject(root, "online", content.online);
    cJSON_AddStringToObject(root, "quote", content.quote);
    cJSON_AddStringToObject(root, "quote_source", content.quote_source);
    cJSON_AddStringToObject(root, "poem_title", content.poem_title);
    cJSON_AddStringToObject(root, "poem_author", content.poem_author);
    cJSON_AddStringToObject(root, "poem", content.poem);
    cJSON_AddStringToObject(root, "english", content.english);
    cJSON_AddStringToObject(root, "english_author", content.english_author);
    cJSON_AddStringToObject(root, "translation", content.translation);
    cJSON_AddStringToObject(root, "attribution",
                            "一言 / 今日诗词 / ZenQuotes / MyMemory；高中篇目含离线精选");
    return root;
}

}  // namespace

esp_err_t initialize(time_t now) {
    if (s_mutex != nullptr) return ESP_OK;
    s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_storage);
    if (s_mutex == nullptr) return ESP_ERR_NO_MEM;
    void* memory = heap_caps_malloc(sizeof(QuoteQueue), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (memory == nullptr) {
        vSemaphoreDelete(s_mutex);
        s_mutex = nullptr;
        return ESP_ERR_NO_MEM;
    }
    s_quotes = new (memory) QuoteQueue{};
    Content cached{};
    bool cache_loaded = load_cache(cached, kCachePath);
    if (!cache_loaded) {
        cached = {};
        cache_loaded = load_cache(cached, "/flash/config/daily.json.bak");
    }
    s_content = cached;
    if (!cache_loaded || cached.day_key != day_key(now)) rotate_day(now);
    s_online_day = s_content.online ? s_content.day_key : 0;
    if (!write_cache(s_content)) ESP_LOGW(kTag, "cannot save daily cache");
    ESP_LOGI(kTag, "daily local cache ready day=%ld queued=%u", static_cast<long>(s_content.day_key),
             static_cast<unsigned>(s_quotes->count));
    return ESP_OK;
}

void tick(time_t now, bool internet_available) {
    if (s_mutex == nullptr) return;
    const int32_t today = day_key(now);
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_content.day_key != today) {
        rotate_day(now);
        s_refresh_requested = false;
        if (!write_cache(s_content)) ESP_LOGW(kTag, "daily rotation write failed");
        publish_update();
    }
    if (s_refresh_requested) {
        s_refresh_requested = false;
        refresh_local_quote(now);
        if (!write_cache(s_content)) ESP_LOGW(kTag, "manual refresh write failed");
        publish_update();
    }
    const bool due = internet_available && !s_running &&
                     (s_online_day != today || s_quote_day != today ||
                      s_quotes->count <= kRefillThreshold) &&
                     esp_timer_get_time() >= s_next_attempt_us;
    if (due) s_running = true;
    xSemaphoreGive(s_mutex);
    if (due && xTaskCreateWithCaps(refresh_task, "daily_refresh", 14 * 1024, nullptr, 3,
                                   nullptr, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        s_running = false;
        s_next_attempt_us = esp_timer_get_time() + kRetryDelayUs;
        xSemaphoreGive(s_mutex);
        ESP_LOGW(kTag, "cannot start daily refresh task");
    }
}

void request_refresh() {
    if (s_mutex == nullptr) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_refresh_requested = true;
    xSemaphoreGive(s_mutex);
}

bool refreshing() {
    if (s_mutex == nullptr) return false;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    const bool value = s_running;
    xSemaphoreGive(s_mutex);
    return value;
}

void current(Content& output) {
    if (s_mutex == nullptr) { output = {}; return; }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    output = s_content;
    xSemaphoreGive(s_mutex);
}

esp_err_t export_json(char** output) {
    if (output == nullptr || s_mutex == nullptr) return ESP_ERR_INVALID_ARG;
    Content snapshot{};
    current(snapshot);
    cJSON* root = to_json(snapshot);
    if (root == nullptr) return ESP_ERR_NO_MEM;
    *output = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return *output == nullptr ? ESP_ERR_NO_MEM : ESP_OK;
}

void free_json(char* output) { cJSON_free(output); }

}  // namespace dormhub::daily
