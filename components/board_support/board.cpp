#include "dormhub/board.hpp"

#include <algorithm>
#include <array>
#include <dirent.h>
#include <cstring>
#include <sys/stat.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/sdmmc_host.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "sdmmc_cmd.h"

#include "dormhub/event.hpp"
#include "dormhub/event_bus.hpp"

namespace dormhub::board {
namespace {

constexpr char kTag[] = "board";
constexpr gpio_num_t kI2cSda = GPIO_NUM_13;
constexpr gpio_num_t kI2cScl = GPIO_NUM_14;
constexpr gpio_num_t kKey = GPIO_NUM_18;
constexpr uint8_t kRtcAddress = 0x51;
constexpr uint8_t kShtc3Address = 0x70;

i2c_master_bus_handle_t s_i2c_bus;
i2c_master_dev_handle_t s_rtc;
i2c_master_dev_handle_t s_shtc3;
adc_oneshot_unit_handle_t s_adc;
adc_cali_handle_t s_adc_calibration;
bool s_adc_calibrated;
bool s_sd_mounted;
sdmmc_card_t* s_sd_card;
StaticSemaphore_t s_sd_mutex_storage;
SemaphoreHandle_t s_sd_mutex;

uint8_t bcd_to_binary(uint8_t value) {
    return static_cast<uint8_t>((value >> 4U) * 10U + (value & 0x0FU));
}

bool valid_bcd(uint8_t value, uint8_t maximum) {
    return (value & 0x0fU) <= 9U && ((value >> 4U) & 0x0fU) <= 9U &&
           bcd_to_binary(value) <= maximum;
}

uint8_t binary_to_bcd(int value) {
    return static_cast<uint8_t>(((value / 10) << 4) | (value % 10));
}

uint8_t crc8(const uint8_t* data, size_t length) {
    uint8_t crc = 0xFF;
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x80U) != 0U ? static_cast<uint8_t>((crc << 1U) ^ 0x31U)
                                      : static_cast<uint8_t>(crc << 1U);
        }
    }
    return crc;
}

esp_err_t add_i2c_device(uint8_t address, i2c_master_dev_handle_t* device) {
    const i2c_device_config_t config{
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = 400000,
        .scl_wait_us = 0,
        .flags = {},
    };
    return i2c_master_bus_add_device(s_i2c_bus, &config, device);
}

void publish_input(InputAction action) {
    Event event{};
    event.type = EventType::kInput;
    event.source = EventSource::kInput;
    event.value_u32 = static_cast<uint32_t>(action);
    event.timestamp_us = static_cast<uint64_t>(esp_timer_get_time());
    const esp_err_t result = EventBus::instance().publish(event, 0);
    if (result != ESP_OK) {
        ESP_LOGW(kTag, "input event dropped: %s", esp_err_to_name(result));
    }
}

void button_task(void*) {
    constexpr int64_t kDebounceUs = 30000;
    // A 400 ms release-to-release window was too strict on the single board
    // key, especially while watching the timer. Keep navigation responsive
    // while allowing a deliberate double click.
    constexpr int64_t kDoubleClickUs = 650000;
    constexpr int64_t kLongPressUs = 800000;
    bool stable_pressed = false;
    bool raw_previous = false;
    int64_t raw_changed_at = esp_timer_get_time();
    int64_t pressed_at = 0;
    int64_t first_release_at = 0;
    bool waiting_second_click = false;
    bool second_press_started = false;
    bool long_sent = false;

    while (true) {
        const int64_t now = esp_timer_get_time();
        const bool raw_pressed = gpio_get_level(kKey) == 0;
        if (raw_pressed != raw_previous) {
            raw_previous = raw_pressed;
            raw_changed_at = now;
        }
        if (raw_pressed != stable_pressed && now - raw_changed_at >= kDebounceUs) {
            stable_pressed = raw_pressed;
            if (stable_pressed) {
                if (waiting_second_click && now - first_release_at <= kDoubleClickUs) {
                    waiting_second_click = false;
                    second_press_started = true;
                } else {
                    second_press_started = false;
                }
                pressed_at = now;
                long_sent = false;
            } else if (long_sent) {
                second_press_started = false;
                publish_input(InputAction::kVoiceStop);
            } else if (second_press_started) {
                second_press_started = false;
                publish_input(InputAction::kPrimary);
            } else {
                waiting_second_click = true;
                first_release_at = now;
            }
        }
        if (stable_pressed && !long_sent && now - pressed_at >= kLongPressUs) {
            waiting_second_click = false;
            second_press_started = false;
            long_sent = true;
            publish_input(InputAction::kVoiceStart);
        }
        if (waiting_second_click && !stable_pressed && now - first_release_at > kDoubleClickUs) {
            waiting_second_click = false;
            publish_input(InputAction::kNext);
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

esp_err_t initialize_i2c() {
    const i2c_master_bus_config_t config{
        .i2c_port = I2C_NUM_0,
        .sda_io_num = kI2cSda,
        .scl_io_num = kI2cScl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0,
        .flags = {.enable_internal_pullup = true, .allow_pd = false},
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&config, &s_i2c_bus), kTag,
                        "I2C bus init failed");
    ESP_RETURN_ON_ERROR(add_i2c_device(kRtcAddress, &s_rtc), kTag,
                        "RTC device registration failed");
    ESP_RETURN_ON_ERROR(add_i2c_device(kShtc3Address, &s_shtc3), kTag,
                        "SHTC3 device registration failed");
    return ESP_OK;
}

esp_err_t initialize_adc() {
    const adc_oneshot_unit_init_cfg_t unit_config{
        .unit_id = ADC_UNIT_1,
        .clk_src = ADC_RTC_CLK_SRC_DEFAULT,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_RETURN_ON_ERROR(adc_oneshot_new_unit(&unit_config, &s_adc), kTag,
                        "ADC init failed");
    const adc_oneshot_chan_cfg_t channel_config{
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    ESP_RETURN_ON_ERROR(adc_oneshot_config_channel(s_adc, ADC_CHANNEL_3,
                                                   &channel_config),
                        kTag, "battery ADC channel failed");
    adc_cali_curve_fitting_config_t cal_config{
        .unit_id = ADC_UNIT_1,
        .chan = ADC_CHANNEL_3,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    if (adc_cali_create_scheme_curve_fitting(&cal_config, &s_adc_calibration) == ESP_OK) {
        s_adc_calibrated = true;
    } else {
        ESP_LOGW(kTag, "ADC calibration unavailable; using characterized estimate");
    }
    return ESP_OK;
}

esp_err_t initialize_button() {
    const gpio_config_t config{
        .pin_bit_mask = 1ULL << static_cast<unsigned>(kKey),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&config), kTag, "KEY GPIO init failed");
    const BaseType_t created = xTaskCreate(button_task, "dormhub_key", 3072, nullptr,
                                           5, nullptr);
    return created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void prepare_sd_directories() {
    constexpr const char* directories[]{"/sdcard/config", "/sdcard/data", "/sdcard/assets",
                                         "/sdcard/assets/audio", "/sdcard/assets/books",
                                         "/sdcard/logs", "/sdcard/backup"};
    for (const char* directory : directories) (void)mkdir(directory, 0775);
}

void initialize_sd() {
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.flags = SDMMC_HOST_FLAG_1BIT;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = GPIO_NUM_38;
    slot.cmd = GPIO_NUM_21;
    slot.d0 = GPIO_NUM_39;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    const esp_vfs_fat_sdmmc_mount_config_t mount{
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024,
        .disk_status_check_enable = false,
        .use_one_fat = false,
    };
    const esp_err_t result = esp_vfs_fat_sdmmc_mount("/sdcard", &host, &slot,
                                                     &mount, &s_sd_card);
    s_sd_mounted = result == ESP_OK;
    if (s_sd_mounted) {
        prepare_sd_directories();
        ESP_LOGI(kTag, "SD card mounted");
    } else {
        ESP_LOGW(kTag, "SD unavailable; continuing offline: %s",
                 esp_err_to_name(result));
    }
}

uint8_t battery_percent(uint16_t millivolts) {
    struct Point { uint16_t mv; uint8_t percent; };
    constexpr std::array<Point, 8> curve{{
        {3300, 0}, {3500, 10}, {3650, 20}, {3750, 40},
        {3850, 60}, {3950, 80}, {4100, 95}, {4200, 100},
    }};
    if (millivolts <= curve.front().mv) return 0;
    if (millivolts >= curve.back().mv) return 100;
    for (size_t i = 1; i < curve.size(); ++i) {
        if (millivolts <= curve[i].mv) {
            const auto& low = curve[i - 1];
            const auto& high = curve[i];
            return static_cast<uint8_t>(low.percent +
                (millivolts - low.mv) * (high.percent - low.percent) /
                    (high.mv - low.mv));
        }
    }
    return 0;
}

}  // namespace

esp_err_t initialize() {
    s_sd_mutex = xSemaphoreCreateMutexStatic(&s_sd_mutex_storage);
    if (s_sd_mutex == nullptr) return ESP_ERR_NO_MEM;
    esp_err_t result = initialize_i2c();
    if (result != ESP_OK) ESP_LOGW(kTag, "I2C subsystem degraded");
    result = initialize_adc();
    if (result != ESP_OK) ESP_LOGW(kTag, "battery subsystem degraded");
    result = initialize_button();
    if (result != ESP_OK) ESP_LOGW(kTag, "button subsystem degraded");
    initialize_sd();
    return ESP_OK;
}

esp_err_t read_rtc(std::tm& value, bool& clock_valid) {
    if (s_rtc == nullptr) return ESP_ERR_INVALID_STATE;
    const uint8_t start = 0x04;
    uint8_t data[7]{};
    ESP_RETURN_ON_ERROR(i2c_master_transmit_receive(s_rtc, &start, 1, data,
                                                    sizeof(data), 1000),
                        kTag, "RTC read failed");
    clock_valid = (data[0] & 0x80U) == 0U && valid_bcd(data[0] & 0x7fU, 59) &&
                  valid_bcd(data[1] & 0x7fU, 59) && valid_bcd(data[2] & 0x3fU, 23) &&
                  valid_bcd(data[3] & 0x3fU, 31) && (data[4] & 0x07U) <= 6U &&
                  valid_bcd(data[5] & 0x1fU, 12) && (data[5] & 0x1fU) != 0 &&
                  valid_bcd(data[6], 99);
    if (!clock_valid) {
        value = {};
        return ESP_OK;
    }
    value = {};
    value.tm_sec = bcd_to_binary(data[0] & 0x7FU);
    value.tm_min = bcd_to_binary(data[1] & 0x7FU);
    value.tm_hour = bcd_to_binary(data[2] & 0x3FU);
    value.tm_mday = bcd_to_binary(data[3] & 0x3FU);
    value.tm_wday = bcd_to_binary(data[4] & 0x07U);
    value.tm_mon = bcd_to_binary(data[5] & 0x1FU) - 1;
    value.tm_year = bcd_to_binary(data[6]) + 100;
    value.tm_isdst = 0;
    std::tm normalized = value;
    if (mktime(&normalized) == static_cast<time_t>(-1) ||
        normalized.tm_year != value.tm_year || normalized.tm_mon != value.tm_mon ||
        normalized.tm_mday != value.tm_mday || normalized.tm_hour != value.tm_hour ||
        normalized.tm_min != value.tm_min || normalized.tm_sec != value.tm_sec) {
        value = {};
        clock_valid = false;
    }
    return ESP_OK;
}

esp_err_t set_rtc(const std::tm& value) {
    if (s_rtc == nullptr) return ESP_ERR_INVALID_STATE;
    std::tm normalized = value;
    if (value.tm_year < 100 || value.tm_year > 199 || value.tm_mon < 0 ||
        value.tm_mon > 11 || value.tm_mday < 1 || value.tm_hour < 0 ||
        value.tm_hour > 23 || value.tm_min < 0 || value.tm_min > 59 ||
        value.tm_sec < 0 || value.tm_sec > 59 ||
        mktime(&normalized) == static_cast<time_t>(-1) ||
        normalized.tm_year != value.tm_year || normalized.tm_mon != value.tm_mon ||
        normalized.tm_mday != value.tm_mday) return ESP_ERR_INVALID_ARG;
    const uint8_t data[8]{
        0x04, binary_to_bcd(value.tm_sec), binary_to_bcd(value.tm_min),
        binary_to_bcd(value.tm_hour), binary_to_bcd(value.tm_mday),
        binary_to_bcd(value.tm_wday), binary_to_bcd(value.tm_mon + 1),
        binary_to_bcd(value.tm_year - 100),
    };
    return i2c_master_transmit(s_rtc, data, sizeof(data), 1000);
}

esp_err_t read_environment(EnvironmentReading& value) {
    value = {};
    if (s_shtc3 == nullptr) return ESP_ERR_INVALID_STATE;
    const uint8_t wake[2]{0x35, 0x17};
    const uint8_t measure[2]{0x78, 0x66};
    esp_err_t result = i2c_master_transmit(s_shtc3, wake, sizeof(wake), 1000);
    if (result != ESP_OK) return result;
    vTaskDelay(pdMS_TO_TICKS(1));
    result = i2c_master_transmit(s_shtc3, measure, sizeof(measure), 1000);
    if (result != ESP_OK) {
        const uint8_t sleep[2]{0xB0, 0x98};
        (void)i2c_master_transmit(s_shtc3, sleep, sizeof(sleep), 1000);
        return result;
    }
    vTaskDelay(pdMS_TO_TICKS(15));
    uint8_t data[6]{};
    result = i2c_master_receive(s_shtc3, data, sizeof(data), 1000);
    const uint8_t sleep[2]{0xB0, 0x98};
    (void)i2c_master_transmit(s_shtc3, sleep, sizeof(sleep), 1000);
    if (result != ESP_OK) return result;
    if (crc8(data, 2) != data[2] || crc8(data + 3, 2) != data[5]) {
        return ESP_ERR_INVALID_CRC;
    }
    const uint16_t raw_temperature = static_cast<uint16_t>((data[0] << 8U) | data[1]);
    const uint16_t raw_humidity = static_cast<uint16_t>((data[3] << 8U) | data[4]);
    value.temperature_centi_c = -4500 +
        static_cast<int32_t>((17500LL * raw_temperature) / 65535LL);
    value.humidity_centi_percent = static_cast<uint32_t>(
        (10000ULL * raw_humidity) / 65535ULL);
    value.valid = true;
    return ESP_OK;
}

esp_err_t read_battery(BatteryReading& value) {
    value = {};
    if (s_adc == nullptr) return ESP_ERR_INVALID_STATE;
    int64_t raw_sum = 0;
    for (int i = 0; i < 16; ++i) {
        int raw = 0;
        ESP_RETURN_ON_ERROR(adc_oneshot_read(s_adc, ADC_CHANNEL_3, &raw), kTag,
                            "battery ADC read failed");
        raw_sum += raw;
    }
    const int raw_average = static_cast<int>(raw_sum / 16);
    int pin_mv = raw_average * 3100 / 4095;
    if (s_adc_calibrated) {
        ESP_RETURN_ON_ERROR(adc_cali_raw_to_voltage(s_adc_calibration, raw_average,
                                                    &pin_mv),
                            kTag, "battery calibration failed");
    }
    value.millivolts = static_cast<uint16_t>(std::clamp(pin_mv * 3, 0, 65535));
    value.percent = battery_percent(value.millivolts);
    value.calibrated = s_adc_calibrated;
    value.valid = true;
    return ESP_OK;
}

bool sd_mounted() { return s_sd_mounted; }

esp_err_t sd_lock(uint32_t timeout_ms) {
    if (!s_sd_mounted || s_sd_mutex == nullptr) return ESP_ERR_NOT_FOUND;
    return xSemaphoreTake(s_sd_mutex, pdMS_TO_TICKS(timeout_ms)) == pdTRUE
               ? ESP_OK
               : ESP_ERR_TIMEOUT;
}

void sd_unlock() {
    if (s_sd_mutex != nullptr) xSemaphoreGive(s_sd_mutex);
}

const char* sd_mount_path() { return "/sdcard"; }

esp_err_t sd_read_test() {
    if (xSemaphoreTake(s_sd_mutex, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    if (!s_sd_mounted || s_sd_card == nullptr) {
        initialize_sd();
        const esp_err_t mount_result = s_sd_mounted ? ESP_OK : ESP_ERR_NOT_FOUND;
        xSemaphoreGive(s_sd_mutex);
        return mount_result;
    }
    esp_err_t result = sdmmc_get_status(s_sd_card);
    if (result == ESP_OK) {
        DIR* root = opendir("/sdcard");
        if (root == nullptr) result = ESP_FAIL;
        else {
            // Reading one directory entry is enough to exercise FAT/VFS data IO.
            (void)readdir(root);
            closedir(root);
        }
    }
    if (result != ESP_OK) {
        ESP_LOGW(kTag, "SD card removed or unhealthy; unmounting");
        (void)esp_vfs_fat_sdcard_unmount("/sdcard", s_sd_card);
        s_sd_card = nullptr;
        s_sd_mounted = false;
    }
    xSemaphoreGive(s_sd_mutex);
    return result;
}

}  // namespace dormhub::board
