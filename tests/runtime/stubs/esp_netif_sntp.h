#pragma once
#include <cstddef>
#include <sys/time.h>
#include "esp_err.h"
struct esp_sntp_config_t {
    bool wait_for_sync;
    void (*sync_cb)(timeval*);
    size_t num_of_servers;
    const char* servers[3];
};
#define ESP_SNTP_SERVER_LIST(...) { __VA_ARGS__ }
#define ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(count, list) {true, nullptr, count, list}
inline esp_sntp_config_t test_sntp_config{};
inline int test_sntp_result = ESP_OK;
inline unsigned test_sntp_inits;
inline unsigned test_sntp_starts;
inline int esp_netif_sntp_init(const esp_sntp_config_t* config) {
    ++test_sntp_inits;
    test_sntp_config = *config;
    return test_sntp_result;
}
inline int esp_netif_sntp_start() {
    ++test_sntp_starts;
    return test_sntp_result;
}
