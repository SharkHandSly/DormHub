#include <cassert>
#include <cstring>
#include <limits>

// Run the real calibration, derived readings, history and NVS boundary logic.
#include "../../components/dormhub_environment/environment.cpp"

static dormhub::board::EnvironmentReading test_sensor{3000, 5000, true};
static esp_err_t test_sensor_result = ESP_OK;
static unsigned test_reads;
static unsigned test_log_count;
static int32_t test_logged_temperature;
static uint32_t test_logged_humidity;
static int32_t test_logged_dewpoint;

namespace dormhub::board {
esp_err_t read_environment(EnvironmentReading& output) {
    ++test_reads;
    output = test_sensor;
    return test_sensor_result;
}
esp_err_t sd_lock(uint32_t) { return ESP_ERR_NOT_FOUND; }
void sd_unlock() {}
}  // namespace dormhub::board

namespace dormhub::storage {
esp_err_t append_environment(time_t, int32_t temperature, uint32_t humidity,
                             int32_t dewpoint, const char*) {
    ++test_log_count;
    test_logged_temperature = temperature;
    test_logged_humidity = humidity;
    test_logged_dewpoint = dewpoint;
    return ESP_OK;
}
}  // namespace dormhub::storage

static void reboot() {
    using namespace dormhub::environment;
    heap_caps_free(s_history);
    s_history = nullptr;
    assert(initialize() == ESP_OK);
}

int main() {
    using namespace dormhub::environment;
    assert(initialize() == ESP_OK);
    assert(temperature_offset_centi_c() == 0);
    assert(sample(1000) == ESP_OK);
    assert(current().temperature_centi_c == 3000);
    assert(current().comfort == Comfort::kHot);
    const int32_t raw_dewpoint = current().dewpoint_centi_c;

    // Calibrate from a fresh sample rather than the previous UI value, and
    // propagate the correction through dewpoint, comfort, CSV, trend and event.
    test_sensor.temperature_centi_c = 2800;
    const unsigned reads_before = test_reads;
    assert(calibrate_temperature(2220, 1300) == ESP_OK);
    assert(test_reads == reads_before + 1);
    assert(raw_temperature_centi_c() == 2800);
    assert(temperature_offset_centi_c() == -580);
    assert(test_nvs_offset == -580);
    assert(current().temperature_centi_c == 2220);
    assert(current().humidity_centi_percent == 5000);
    assert(current().dewpoint_centi_c < raw_dewpoint);
    assert(current().comfort == Comfort::kComfortable);
    assert(test_logged_temperature == 2220 && test_logged_humidity == 5000);
    assert(test_logged_dewpoint == current().dewpoint_centi_c);
    assert(dormhub::test_environment_event.value_i32 == 2220 &&
           dormhub::test_environment_event.value_u32 == 5000);
    TrendPoint points[2]{};
    const size_t count = trend(1301, 1, 1, points, 2);
    assert(count == 1 && points[0].temperature_centi_c == 2220);

    // Offset survives a reboot and continues measuring changing temperature.
    reboot();
    assert(temperature_offset_centi_c() == -580);
    test_sensor.temperature_centi_c = 2733;
    assert(sample(1600) == ESP_OK);
    assert(current().temperature_centi_c == 2153);

    // Repeated calibration replaces the absolute difference; it never adds
    // another correction to an already corrected reading.
    test_sensor.temperature_centi_c = 2720;
    test_sensor.humidity_centi_percent = 6100;
    assert(calibrate_temperature(2220, 1610) == ESP_OK);
    assert(temperature_offset_centi_c() == -500);
    assert(current().temperature_centi_c == 2220);
    assert(current().humidity_centi_percent == 6100);
    reboot();
    assert(temperature_offset_centi_c() == -500);
    assert(sample(1700) == ESP_OK);

    // None of the persistence failures changes the active correction, current
    // reading, or raw value, and an unsuccessful set never commits.
    const auto previous = current();
    const int32_t previous_raw = raw_temperature_centi_c();
    const unsigned previous_logs = test_log_count;
    auto unchanged = [&] {
        assert(temperature_offset_centi_c() == -500);
        assert(current().temperature_centi_c == previous.temperature_centi_c);
        assert(current().humidity_centi_percent == previous.humidity_centi_percent);
        assert(current().dewpoint_centi_c == previous.dewpoint_centi_c);
        assert(raw_temperature_centi_c() == previous_raw);
        assert(test_log_count == previous_logs);
    };
    test_sensor.temperature_centi_c = 2600;
    test_nvs_open_result = ESP_FAIL;
    assert(calibrate_temperature(2220, 2000) == ESP_FAIL);
    unchanged();
    test_nvs_open_result = ESP_OK;
    test_nvs_set_result = ESP_FAIL;
    const unsigned commits_before = test_nvs_commits;
    assert(calibrate_temperature(2220, 2000) == ESP_FAIL);
    assert(test_nvs_commits == commits_before);
    unchanged();
    test_nvs_set_result = ESP_OK;
    test_nvs_commit_result = ESP_FAIL;
    assert(calibrate_temperature(2220, 2000) == ESP_FAIL);
    unchanged();
    assert(test_nvs_offset == -500);
    test_nvs_commit_result = ESP_OK;

    // Invalid or unavailable samples and out-of-range corrections never write
    // to NVS. Extreme values must not overflow the difference calculation.
    const unsigned writes_before = test_nvs_writes;
    test_sensor_result = ESP_ERR_TIMEOUT;
    assert(calibrate_temperature(2220, 2000) == ESP_ERR_TIMEOUT);
    test_sensor_result = ESP_OK;
    test_sensor.valid = false;
    assert(calibrate_temperature(2220, 2000) == ESP_ERR_INVALID_STATE);
    test_sensor.valid = true;
    test_sensor.temperature_centi_c = 5000;
    assert(calibrate_temperature(2220, 2000) == ESP_ERR_INVALID_ARG);
    test_sensor.temperature_centi_c = std::numeric_limits<int32_t>::min();
    assert(calibrate_temperature(2220, 2000) == ESP_ERR_INVALID_ARG);
    assert(calibrate_temperature(-4001, 2000) == ESP_ERR_INVALID_ARG);
    assert(calibrate_temperature(12501, 2000) == ESP_ERR_INVALID_ARG);
    assert(test_nvs_writes == writes_before);
    unchanged();

    // Corrupt/unreadable persisted offsets do not prevent startup and fall
    // back to uncorrected readings, including when the NVS namespace is absent.
    test_nvs_offset = 2001;
    reboot();
    assert(temperature_offset_centi_c() == 0);
    test_nvs_offset = -500;
    test_nvs_read_result = ESP_FAIL;
    reboot();
    assert(temperature_offset_centi_c() == 0);
    test_nvs_read_result = ESP_OK;
    test_nvs_open_result = ESP_ERR_NVS_NOT_FOUND;
    reboot();
    assert(temperature_offset_centi_c() == 0);
    test_nvs_open_result = ESP_OK;
    test_sensor.temperature_centi_c = 2500;
    assert(sample(2300) == ESP_OK);
    assert(current().temperature_centi_c == 2500);
    heap_caps_free(s_history);
    std::puts("Environment calibration, persistence and failure tests passed");
}
