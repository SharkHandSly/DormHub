#include "time_sync.hpp"

#include <atomic>
#include <ctime>

#include "dormhub/board.hpp"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"

namespace dormhub::time_sync {
namespace {
constexpr char kTag[] = "time_sync";
constexpr int64_t kRetryUs = 30LL * 1000000;
constexpr const char* kServers[]{"ntp.aliyun.com", "ntp.tencent.com", "pool.ntp.org"};
std::atomic_bool s_updated{false};
bool s_initialized;
bool s_connected;
bool s_rtc_pending;
int64_t s_next_start_us;
int64_t s_next_rtc_us;

void on_sync(timeval*) {
    // lwIP has already set the system clock. Keep I2C/RTC work out of its task.
    s_updated.store(true);
}
}

bool tick(bool station_connected) {
    const int64_t uptime = esp_timer_get_time();
    if (!station_connected) {
        s_connected = false;
        s_next_start_us = 0;
    } else if (!s_connected && uptime >= s_next_start_us) {
        esp_err_t result;
        if (!s_initialized) {
            esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
                1, ESP_SNTP_SERVER_LIST(kServers[0]));
            // Older local sdkconfig files may still allow only one server.
            // Use every available slot without breaking those incremental builds.
            constexpr size_t slots = sizeof(config.servers) / sizeof(config.servers[0]);
            config.num_of_servers = slots < 3 ? slots : 3;
            for (size_t i = 0; i < config.num_of_servers; ++i) config.servers[i] = kServers[i];
            config.wait_for_sync = false;
            config.sync_cb = on_sync;
            result = esp_netif_sntp_init(&config);
            s_initialized = result == ESP_OK;
        } else {
            result = esp_netif_sntp_start();
        }
        s_connected = result == ESP_OK;
        s_next_start_us = uptime + kRetryUs;
        if (result != ESP_OK) ESP_LOGW(kTag, "SNTP start failed: %s", esp_err_to_name(result));
    }

    const bool updated = s_updated.exchange(false);
    if (updated) {
        s_rtc_pending = true;
        s_next_rtc_us = 0;
        ESP_LOGI(kTag, "NTP synchronized system clock");
    }
    if (s_rtc_pending && uptime >= s_next_rtc_us) {
        // Use the current corrected time, not an old callback timestamp.
        const time_t now = time(nullptr);
        std::tm local{};
        localtime_r(&now, &local);
        const esp_err_t result = board::set_rtc(local);
        s_rtc_pending = result != ESP_OK;
        s_next_rtc_us = uptime + kRetryUs;
        if (result != ESP_OK) ESP_LOGW(kTag, "RTC write failed: %s", esp_err_to_name(result));
    }
    return updated;
}
}
