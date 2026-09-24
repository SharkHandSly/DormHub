#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "../../main/time_sync.cpp"

static time_t test_now = 1790265600; // 2026-09-24 16:00 UTC / Sep 25 00:00 CST
static unsigned rtc_writes;
static int rtc_result = ESP_OK;
static std::tm rtc_value;
extern "C" time_t __wrap_time(time_t* output) {
    if (output) *output = test_now;
    return test_now;
}
namespace dormhub::board {
esp_err_t set_rtc(const std::tm& local) {
    ++rtc_writes;
    rtc_value = local;
    return rtc_result;
}
}
int main() {
    using dormhub::time_sync::tick;
    setenv("TZ", "CST-8", 1);
    tzset();
    assert(!tick(false));
    assert(test_sntp_inits == 0 && rtc_writes == 0);
    test_sntp_result = ESP_FAIL;
    assert(!tick(true));
    assert(test_sntp_inits == 1);
    assert(!tick(true));
    assert(test_sntp_inits == 1);
    test_uptime += 30LL * 1000000;
    test_sntp_result = ESP_OK;
    assert(!tick(true));
    assert(test_sntp_inits == 2);
    assert(!test_sntp_config.wait_for_sync);
    assert(test_sntp_config.num_of_servers == 3);
    assert(std::strcmp(test_sntp_config.servers[0], "ntp.aliyun.com") == 0);
    assert(!tick(true));
    assert(test_sntp_starts == 0);
    test_sntp_config.sync_cb(nullptr);
    assert(rtc_writes == 0); // callback must not touch I2C
    rtc_result = ESP_FAIL;
    assert(tick(true));
    assert(rtc_writes == 1);
    assert(rtc_value.tm_year == 126 && rtc_value.tm_mon == 8 && rtc_value.tm_mday == 25);
    assert(rtc_value.tm_hour == 0);
    assert(!tick(true));
    assert(rtc_writes == 1);
    test_uptime += 30LL * 1000000;
    test_now += 30;
    rtc_result = ESP_OK;
    assert(!tick(false)); // retain corrected system time while disconnected
    assert(rtc_writes == 2 && rtc_value.tm_sec == 30);
    assert(!tick(true));
    assert(test_sntp_starts == 1 && test_sntp_inits == 2);
    test_now += 3600;
    test_sntp_config.sync_cb(nullptr); // periodic correction also persists
    assert(tick(true));
    assert(rtc_writes == 3 && rtc_value.tm_hour == 1);
    assert(!tick(true));
    std::puts("NTP startup, reconnect, CST conversion and RTC retry tests passed");
}
