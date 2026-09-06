#include "dormhub/daily.hpp"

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

StaticSemaphore_t s_mutex_storage{};
SemaphoreHandle_t s_mutex;
Content s_content{};
bool s_running;
int32_t s_online_day;
int64_t s_next_attempt_us;

int32_t day_key(time_t now) {
    std::tm local{};
    localtime_r(&now, &local);
    return (local.tm_year + 1900) * 1000 + local.tm_yday;
}

void set_fallback(Content& content, time_t now) {
    const int32_t key = day_key(now);
    const size_t index = static_cast<size_t>(key >= 0 ? key : -key) %
                         (sizeof(kPoems) / sizeof(kPoems[0]));
    const PoemSeed& poem = kPoems[index];
    content.day_key = key;
    content.updated_epoch = now;
    content.online = false;
    std::snprintf(content.quote, sizeof(content.quote), "%s",
                  "日日行，不怕千万里；常常做，不怕千万事。");
    std::snprintf(content.quote_source, sizeof(content.quote_source), "%s", "离线精选 · 金樱");
    std::snprintf(content.poem_title, sizeof(content.poem_title), "%s", poem.title);
    std::snprintf(content.poem_author, sizeof(content.poem_author), "%s", poem.author);
    std::snprintf(content.poem, sizeof(content.poem), "%s", poem.text);
    std::snprintf(content.english, sizeof(content.english), "%s",
                  "The secret of getting ahead is getting started.");
    std::snprintf(content.english_author, sizeof(content.english_author), "%s", "Mark Twain");
    std::snprintf(content.translation, sizeof(content.translation), "%s",
                  "取得进展的秘诀，就是立即开始。");
}

bool write_cache(const Content& content) {
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) return false;
    cJSON_AddNumberToObject(root, "schema", 1);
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

bool load_cache(Content& content) {
    FILE* file = std::fopen(kCachePath, "rb");
    if (file == nullptr) return false;
    struct stat status{};
    if (fstat(fileno(file), &status) != 0 || status.st_size <= 0 || status.st_size > 8192) {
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
    const bool valid = cJSON_IsNumber(schema) && schema->valueint == 1 && cJSON_IsNumber(day);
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
    cJSON_Delete(root);
    return valid && content.quote[0] != '\0' && content.poem[0] != '\0' &&
           content.english[0] != '\0';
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

bool fetch_quote(Content& content) {
    cJSON* root = nullptr;
    if (!get_json("https://v1.hitokoto.cn/?c=d&c=k&encode=json&charset=utf-8&max_length=42",
                  nullptr, &root)) return false;
    const char* quote = nullptr;
    const char* source = nullptr;
    const bool ok = json_string(root, "hitokoto", &quote);
    (void)json_string(root, "from", &source);
    if (ok) {
        std::snprintf(content.quote, sizeof(content.quote), "%s", quote);
        std::snprintf(content.quote_source, sizeof(content.quote_source), "一言 · %s",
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

void refresh_task(void*) {
    Content candidate{};
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    candidate = s_content;
    xSemaphoreGive(s_mutex);
    const Content previous = candidate;
    const bool quote_ok = fetch_quote(candidate);
    const bool poem_ok = fetch_poem(candidate);
    const bool english_ok = fetch_english(candidate);
    const bool translation_ok = english_ok && fetch_translation(candidate);
    if (english_ok && !translation_ok) {
        std::snprintf(candidate.english, sizeof(candidate.english), "%s", previous.english);
        std::snprintf(candidate.english_author, sizeof(candidate.english_author), "%s",
                      previous.english_author);
        std::snprintf(candidate.translation, sizeof(candidate.translation), "%s",
                      previous.translation);
    }
    time_t now = 0;
    time(&now);
    candidate.day_key = day_key(now);
    candidate.updated_epoch = now;
    // A day is complete only when both quote feeds and the translation have
    // succeeded. Poetry is optional because the curated high-school fallback
    // is deliberately preferred over an unrelated random poem.
    candidate.online = quote_ok && english_ok && translation_ok;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_content = candidate;
    s_online_day = candidate.online ? candidate.day_key : 0;
    s_next_attempt_us = candidate.online ? 0 : esp_timer_get_time() + kRetryDelayUs;
    s_running = false;
    xSemaphoreGive(s_mutex);
    if (!write_cache(candidate)) ESP_LOGW(kTag, "daily cache write failed");
    ESP_LOGI(kTag, "daily refresh quote=%s poem=%s english=%s translation=%s",
             quote_ok ? "ok" : "fallback", poem_ok ? "api" : "curated",
             english_ok ? "ok" : "fallback", translation_ok ? "ok" : "fallback");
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
    Content fallback{};
    set_fallback(fallback, now);
    Content cached{};
    const bool cache_loaded = load_cache(cached);
    if (cache_loaded) {
        if (cached.day_key == fallback.day_key) fallback = cached;
        else std::snprintf(fallback.poetry_token, sizeof(fallback.poetry_token), "%s",
                           cached.poetry_token);
    }
    s_content = fallback;
    s_online_day = fallback.online ? fallback.day_key : 0;
    if (!cache_loaded || cached.day_key != fallback.day_key) {
        if (!write_cache(fallback)) ESP_LOGW(kTag, "cannot create daily cache");
    }
    ESP_LOGI(kTag, "daily local cache ready day=%ld source=%s", static_cast<long>(fallback.day_key),
             fallback.online ? "online-cache" : "offline-curated");
    return ESP_OK;
}

void tick(time_t now, bool internet_available) {
    if (s_mutex == nullptr) return;
    const int32_t today = day_key(now);
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_content.day_key != today) {
        char token[sizeof(s_content.poetry_token)]{};
        std::snprintf(token, sizeof(token), "%s", s_content.poetry_token);
        set_fallback(s_content, now);
        std::snprintf(s_content.poetry_token, sizeof(s_content.poetry_token), "%s", token);
        s_online_day = 0;
        (void)write_cache(s_content);
        publish_update();
    }
    const bool due = internet_available && !s_running && s_online_day != today &&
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
    s_online_day = 0;
    s_next_attempt_us = 0;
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
