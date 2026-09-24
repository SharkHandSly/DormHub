#pragma once
#include <cstdio>
#include <cstring>
#include <string>
#include "esp_err.h"
constexpr int HTTP_EVENT_ON_DATA = 1;
struct esp_http_client_event_t {
    void* user_data;
    int event_id;
    int data_len;
    void* data;
};
struct esp_http_client_config_t {
    const char* url;
    int (*event_handler)(esp_http_client_event_t*);
    void* user_data;
    int (*crt_bundle_attach)(void*);
    int timeout_ms;
    int buffer_size;
    int buffer_size_tx;
    bool keep_alive_enable;
};
using esp_http_client_handle_t = esp_http_client_config_t*;
inline bool test_network = true;
inline bool test_translation = true;
inline unsigned test_quote_requests = 0;
inline void (*test_during_request)() = nullptr;
inline auto esp_http_client_init(const esp_http_client_config_t* config) {
    return new esp_http_client_config_t(*config);
}
inline int esp_http_client_set_header(esp_http_client_handle_t, const char*, const char*) { return ESP_OK; }
inline int esp_http_client_perform(esp_http_client_handle_t client) {
    if (test_during_request) {
        auto callback = test_during_request;
        test_during_request = nullptr;
        callback();
    }
    if (!test_network) return ESP_FAIL;
    std::string response;
    if (std::strstr(client->url, "hitokoto")) {
        response = "{\"hitokoto\":\"cached-" + std::to_string(++test_quote_requests) + "\",\"from\":\"test\"}";
    } else if (std::strstr(client->url, "mymemory")) {
        if (!test_translation) return ESP_FAIL;
        response = R"({"responseData":{"translatedText":"translation"}})";
    } else if (std::strstr(client->url, "zenquotes")) {
        response = R"([{"q":"English quote","a":"Test author"}])";
    } else {
        return ESP_FAIL;  // optional poetry uses the curated fallback
    }
    esp_http_client_event_t event{client->user_data, HTTP_EVENT_ON_DATA,
                                 static_cast<int>(response.size()), response.data()};
    return client->event_handler(&event);
}
inline int esp_http_client_get_status_code(esp_http_client_handle_t) { return 200; }
inline void esp_http_client_cleanup(esp_http_client_handle_t client) { delete client; }
