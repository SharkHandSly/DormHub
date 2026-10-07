#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <fcntl.h>
#include <sys/time.h>
#include <unistd.h>

#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "time_sync.hpp"
#include "player_navigation.hpp"

#include "dormhub/board.hpp"
#include "dormhub/ble.hpp"
#include "dormhub/academic.hpp"
#include "dormhub/audio.hpp"
#include "dormhub/daily.hpp"
#include "dormhub/environment.hpp"
#include "dormhub/event.hpp"
#include "dormhub/event_bus.hpp"
#include "dormhub/focus.hpp"
#include "dormhub/model.hpp"
#include "dormhub/ota.hpp"
#include "dormhub/platform.hpp"
#include "dormhub/power.hpp"
#include "dormhub/player.hpp"
#include "dormhub/scheduler.hpp"
#include "dormhub/storage.hpp"
#include "dormhub/ui.hpp"
#include "dormhub/web.hpp"
#include "dormhub/voice.hpp"

namespace {

constexpr char kTag[] = "dormhub";

time_t tm_to_epoch(std::tm value) {
    value.tm_isdst = 0;
    return mktime(&value);
}

bool parse_build_time(std::tm& value) {
    char month_name[4]{};
    int day = 0;
    int year = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
    if (std::sscanf(__DATE__, "%3s %d %d", month_name, &day, &year) != 3 ||
        std::sscanf(__TIME__, "%d:%d:%d", &hour, &minute, &second) != 3) {
        return false;
    }
    constexpr const char* months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                      "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    int month = -1;
    for (int i = 0; i < 12; ++i) {
        if (std::strcmp(month_name, months[i]) == 0) month = i;
    }
    if (month < 0) return false;
    value = {};
    value.tm_year = year - 1900;
    value.tm_mon = month;
    value.tm_mday = day;
    value.tm_hour = hour;
    value.tm_min = minute;
    value.tm_sec = second;
    value.tm_isdst = 0;
    (void)mktime(&value);
    return true;
}

void utf8_prefix(const char* source, char* destination, size_t capacity,
                 size_t max_codepoints) {
    if (capacity == 0) return;
    size_t input = 0;
    size_t output = 0;
    size_t codepoints = 0;
    while (source[input] != '\0' && codepoints < max_codepoints) {
        const unsigned char lead = static_cast<unsigned char>(source[input]);
        size_t bytes = 1;
        if ((lead & 0xf0U) == 0xe0U) bytes = 3;
        else if ((lead & 0xe0U) == 0xc0U) bytes = 2;
        else if ((lead & 0xf8U) == 0xf0U) bytes = 4;
        if (output + bytes >= capacity) break;
        bool complete = true;
        for (size_t i = 1; i < bytes; ++i) {
            if (source[input + i] == '\0' ||
                (static_cast<unsigned char>(source[input + i]) & 0xc0U) != 0x80U) {
                complete = false;
                break;
            }
        }
        if (!complete) break;
        std::memcpy(destination + output, source + input, bytes);
        output += bytes;
        input += bytes;
        ++codepoints;
    }
    destination[output] = '\0';
}

class Application final {
public:
    esp_err_t initialize() {
        setenv("TZ", "CST-8", 1);
        tzset();
        auto& model = dormhub::Model::instance();
        day_courses_ = static_cast<dormhub::academic::CourseOccurrence*>(
            heap_caps_calloc(dormhub::academic::kMaxDayCourses,
                             sizeof(dormhub::academic::CourseOccurrence),
                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        ESP_RETURN_ON_FALSE(day_courses_ != nullptr, ESP_ERR_NO_MEM, kTag,
                            "timetable buffer allocation failed");
        ESP_RETURN_ON_ERROR(dormhub::board::initialize(), kTag, "board init failed");
        const esp_err_t storage_result = dormhub::storage::initialize();
        if (storage_result != ESP_OK) {
            ESP_LOGW(kTag, "storage started in degraded mode: %s",
                     esp_err_to_name(storage_result));
        }
        ESP_RETURN_ON_ERROR(model.initialize(), kTag, "model init failed");
        // Establish the per-device OTA/Web secret before examining an SD update.
        // This prevents a legacy default password from authenticating first-boot OTA.
        ESP_RETURN_ON_ERROR(dormhub::web::ensure_management_password(), kTag,
                            "management password init failed");
        const esp_err_t audio_result = dormhub::audio::initialize();
        if (audio_result != ESP_OK) {
            ESP_LOGW(kTag, "audio subsystem degraded: %s", esp_err_to_name(audio_result));
        }
        const esp_err_t sync_result = dormhub::storage::sync_model_files();
        if (sync_result != ESP_OK) {
            ESP_LOGW(kTag, "initial JSON sync incomplete: %s", esp_err_to_name(sync_result));
        }
        const esp_err_t sd_ota_result = dormhub::ota::apply_sd_update_if_present();
        if (sd_ota_result != ESP_OK && sd_ota_result != ESP_ERR_NOT_FOUND) {
            ESP_LOGW(kTag, "SD OTA rejected: %s", esp_err_to_name(sd_ota_result));
        }
        ESP_RETURN_ON_ERROR(dormhub::environment::initialize(), kTag,
                            "environment service init failed");
        ESP_RETURN_ON_ERROR(dormhub::scheduler::initialize(), kTag,
                            "scheduler init failed");
        ESP_RETURN_ON_ERROR(dormhub::power::initialize(), kTag, "power manager init failed");
        // The RGB/SPI display driver needs DMA-capable internal memory too, so
        // reserve its buffers before the radio and speech stacks start.
        ESP_RETURN_ON_ERROR(dormhub::ui::initialize(), kTag, "UI init failed");
        const esp_err_t player_result = dormhub::player::initialize();
        if (player_result != ESP_OK) {
            ESP_LOGW(kTag, "music player unavailable: %s", esp_err_to_name(player_result));
        }
        state_.page = dormhub::ui::Page::kMusic;
        // The ESP32-S3 cannot fit the display DMA pool, SoftAP, BLE controller
        // and ESP-SR in internal RAM at the same time.  SoftAP is the default
        // provisioning channel; disabling it in settings selects BLE on the
        // next boot instead.
        ESP_RETURN_ON_ERROR(model.lock(), kTag, "model lock failed");
        const bool softap_enabled = model.state().settings.softap_enabled != 0;
        model.unlock();
        if (softap_enabled) {
            const esp_err_t web_result = dormhub::web::initialize();
            if (web_result != ESP_OK) {
                ESP_LOGW(kTag, "local Web configuration unavailable: %s",
                         esp_err_to_name(web_result));
            }
            ESP_LOGI(kTag, "radio arbitration: SoftAP active, BLE deferred");
        } else {
            const esp_err_t ble_result = dormhub::ble::initialize();
            if (ble_result != ESP_OK) {
                ESP_LOGW(kTag, "BLE control unavailable: %s", esp_err_to_name(ble_result));
            }
            ESP_LOGI(kTag, "radio arbitration: BLE active, SoftAP disabled");
        }
        const esp_err_t voice_result = dormhub::voice::initialize();
        if (voice_result != ESP_OK) {
            ESP_LOGW(kTag, "push-to-talk voice unavailable: %s", esp_err_to_name(voice_result));
        }
        initialize_clock();
        time_t daily_now = 0;
        time(&daily_now);
        ESP_RETURN_ON_ERROR(dormhub::daily::initialize(daily_now), kTag,
                            "daily content init failed");
        sample_environment();
        sample_battery();
        state_.sd_online = dormhub::board::sd_read_test() == ESP_OK;
        ESP_LOGI(kTag, "hardware env=%ld.%02ldC humidity=%lu.%02lu%% battery=%umV/%u%% sd=%s",
                 static_cast<long>(state_.temperature_centi_c / 100),
                 static_cast<long>(std::abs(state_.temperature_centi_c % 100)),
                 static_cast<unsigned long>(state_.humidity_centi_percent / 100),
                 static_cast<unsigned long>(state_.humidity_centi_percent % 100),
                 state_.battery_mv, state_.battery_percent,
                 state_.sd_online ? "mounted" : "absent");
        refresh_model_view();
        ESP_RETURN_ON_ERROR(dormhub::ui::update(state_), kTag, "initial UI update failed");
        return dormhub::ota::confirm_running_image();
    }

    void run() {
        // USB is the secondary logging console in the board configuration;
        // stdin belongs to UART0, so read USB's existing VFS device explicitly.
        // Nonblocking VFS reads require the driver's RX ring buffer on IDF 5.5.1.
        esp_err_t console_result = ESP_OK;
        if (!usb_serial_jtag_is_driver_installed()) {
            usb_serial_jtag_driver_config_t config{};
            config.tx_buffer_size = 256;
            config.rx_buffer_size = 256;
            console_result = usb_serial_jtag_driver_install(&config);
        }
        if (console_result == ESP_OK) {
            usb_serial_jtag_vfs_use_driver();
            temperature_console_fd_ = open("/dev/secondary", O_RDONLY | O_NONBLOCK);
        }
        if (temperature_console_fd_ < 0) ESP_LOGW(kTag, "USB temperature console unavailable");
        int64_t last_second = esp_timer_get_time();
        int64_t last_environment = 0;
        int64_t last_battery = 0;
        int64_t last_log = 0;
        while (true) {
            poll_temperature_console();
            dormhub::Event event{};
            if (dormhub::EventBus::instance().receive(event, pdMS_TO_TICKS(100)) == ESP_OK) {
                handle_event(event);
            }
            const int64_t now_us = esp_timer_get_time();
            if (now_us - last_second >= 1000000) {
                const uint32_t elapsed = static_cast<uint32_t>((now_us - last_second) / 1000000);
                last_second += static_cast<int64_t>(elapsed) * 1000000;
                tick(elapsed);
                time_t daily_now = 0;
                time(&daily_now);
                dormhub::daily::tick(daily_now, dormhub::web::station_connected());
                // The elapsed readout advances once a second, and the UI only
                // repaints when dirty, so playback needs to keep it marked.
                if (state_.page == dormhub::ui::Page::kMusic ||
                    dormhub::audio::playback_active()) dirty_ = true;
            }
            if (now_us - last_environment >= 10000000) {
                last_environment = now_us;
                sample_environment();
                dirty_ = true;
            }
            if (now_us - last_battery >= 30000000) {
                last_battery = now_us;
                sample_battery();
                state_.sd_online = dormhub::board::sd_read_test() == ESP_OK;
                dirty_ = true;
            }
            if (now_us - last_log >= 60000000) {
                last_log = now_us;
                ESP_LOGI(kTag, "health heap=%" PRIu32 " min_heap=%" PRIu32
                         " rtc=%s env=%s sd=%s",
                         esp_get_free_heap_size(), esp_get_minimum_free_heap_size(),
                         state_.time_valid ? "ok" : "fail",
                         state_.environment_valid ? "ok" : "fail",
                         state_.sd_online ? "ok" : "absent");
            }
            if (dirty_) {
                refresh_model_view();
                const esp_err_t result = dormhub::ui::update(state_);
                if (result != ESP_OK) ESP_LOGW(kTag, "UI update failed: %s", esp_err_to_name(result));
                dirty_ = false;
            }
        }
    }

private:
    static const char* player_error_text(esp_err_t error) {
        switch (error) {
            case ESP_OK: return "";
            case ESP_ERR_NOT_FOUND: return "找不到可播放的曲目";
            case ESP_ERR_NOT_SUPPORTED: return "音频格式不支持";
            case ESP_ERR_INVALID_STATE: return "播放器暂不可用";
            case ESP_ERR_INVALID_ARG: return "曲目或播放位置无效";
            case ESP_ERR_NO_MEM: return "播放器内存不足";
            case ESP_ERR_TIMEOUT: return "设备忙，请稍后重试";
            default: return "播放失败，请检查音频文件";
        }
    }

    void refresh_player_view() {
        const auto snapshot = dormhub::player::status();
        if (player_user_error_ != ESP_OK && esp_timer_get_time() - player_error_at_us_ > 5000000) {
            player_user_error_ = ESP_OK;
        }
        state_.playback_state = static_cast<uint8_t>(snapshot.playback.state);
        state_.playback_elapsed_seconds = snapshot.playback.elapsed_seconds;
        state_.playback_total_seconds = snapshot.playback.total_seconds;
        strlcpy(state_.playback_name, snapshot.playback.name, sizeof(state_.playback_name));
        state_.playback_track_index = snapshot.current_index;
        state_.playback_track_count = snapshot.track_count;
        state_.playback_mode = static_cast<uint8_t>(snapshot.mode);
        state_.playback_loading = snapshot.loading;
        state_.playback_available = dormhub::audio::available();
        state_.playback_sd_online = snapshot.sd_online;
        const auto error = player_user_error_ != ESP_OK ? player_user_error_ : snapshot.last_error;
        strlcpy(state_.playback_error, player_error_text(error), sizeof(state_.playback_error));
        player_navigation_.reconcile(snapshot.track_count);
        state_.player_control = player_navigation_.control;
        state_.player_library_view = player_navigation_.library;
        state_.player_library_cursor = player_navigation_.cursor;
        state_.player_library_top = player_navigation_.top(snapshot.track_count);
        for (uint16_t row = 0; row < 4; ++row) {
            dormhub::storage::AudioEntry entry{};
            if (dormhub::player::library_entry(state_.player_library_top + row, &entry) == ESP_OK) {
                strlcpy(state_.player_library_names[row], entry.name,
                        sizeof(state_.player_library_names[row]));
            } else state_.player_library_names[row][0] = '\0';
        }
        if (state_.playback_name[0] == '\0' && snapshot.current_index < snapshot.track_count) {
            dormhub::storage::AudioEntry entry{};
            if (dormhub::player::library_entry(snapshot.current_index, &entry) == ESP_OK) {
                strlcpy(state_.playback_name, entry.name, sizeof(state_.playback_name));
            }
        }
    }

    esp_err_t adjust_player_volume(int change, bool toggle_mute = false) {
        auto& model = dormhub::Model::instance();
        esp_err_t result = model.lock();
        if (result != ESP_OK) return result;
        auto settings = model.state().settings;
        if (toggle_mute) settings.muted = settings.muted == 0;
        else settings.volume_percent = static_cast<uint8_t>(
            std::clamp(static_cast<int>(settings.volume_percent) + change, 0, 100));
        result = model.set_settings(settings);
        model.unlock();
        if (result == ESP_OK) result = dormhub::audio::apply_settings();
        return result;
    }

    void execute_player_control() {
        const auto snapshot = dormhub::player::status();
        if (player_navigation_.library) {
            player_navigation_.reconcile(snapshot.track_count);
            if (player_navigation_.cursor < snapshot.track_count) {
                player_user_error_ = dormhub::player::play_index(player_navigation_.cursor);
                if (player_user_error_ == ESP_OK) {
                    player_navigation_.library = false;
                    player_navigation_.control = 0;
                }
            } else if (player_navigation_.cursor == snapshot.track_count) {
                player_user_error_ = dormhub::player::refresh_library();
                player_navigation_.reconcile(dormhub::player::status().track_count);
            } else {
                player_navigation_.library = false;
                player_user_error_ = ESP_OK;
            }
            return;
        }
        using Control = dormhub::ui::PlayerControl;
        player_user_error_ = ESP_OK;
        switch (static_cast<Control>(player_navigation_.control)) {
            case Control::kPlayPause: player_user_error_ = dormhub::player::toggle(); break;
            case Control::kPrevious: player_user_error_ = dormhub::player::previous(); break;
            case Control::kNext: player_user_error_ = dormhub::player::next(); break;
            case Control::kSeekBack:
                if (snapshot.loading || snapshot.playback.total_seconds == 0) {
                    player_user_error_ = ESP_ERR_INVALID_STATE;
                    break;
                }
                player_user_error_ = dormhub::player::seek(snapshot.playback.elapsed_seconds > 10
                    ? snapshot.playback.elapsed_seconds - 10 : 0);
                break;
            case Control::kSeekForward:
                if (snapshot.loading || snapshot.playback.total_seconds == 0) {
                    player_user_error_ = ESP_ERR_INVALID_STATE;
                    break;
                }
                player_user_error_ = dormhub::player::seek(static_cast<uint32_t>(
                    std::min<uint64_t>(static_cast<uint64_t>(snapshot.playback.elapsed_seconds) + 10,
                                      snapshot.playback.total_seconds)));
                break;
            case Control::kVolumeDown: player_user_error_ = adjust_player_volume(-10); break;
            case Control::kVolumeUp: player_user_error_ = adjust_player_volume(10); break;
            case Control::kMute: player_user_error_ = adjust_player_volume(0, true); break;
            case Control::kMode:
                player_user_error_ = dormhub::player::set_mode(static_cast<dormhub::player::Mode>(
                    (static_cast<unsigned>(snapshot.mode) + 1U) % 4U));
                break;
            case Control::kLibrary:
                player_user_error_ = dormhub::player::refresh_library();
                {
                    const auto library = dormhub::player::status();
                    player_navigation_.open_library(library.track_count, library.current_index);
                }
                break;
            case Control::kStop: dormhub::player::stop(); break;
            case Control::kOverview: state_.page = dormhub::ui::Page::kHome; break;
            default: break;
        }
    }

    void report_temperature() {
        const auto& reading = dormhub::environment::current();
        ESP_LOGI(kTag, "temperature raw_centi=%" PRIi32 " offset_centi=%" PRIi32
                 " corrected_centi=%" PRIi32 " humidity_centi=%" PRIu32 " valid=%d",
                 dormhub::environment::raw_temperature_centi_c(),
                 dormhub::environment::temperature_offset_centi_c(),
                 reading.temperature_centi_c, reading.humidity_centi_percent,
                 reading.valid ? 1 : 0);
    }

    void handle_usb_command() {
        if (std::strcmp(temperature_command_, "AUDIO READ") == 0) {
            const auto stats = dormhub::audio::stream_diagnostics();
            ESP_LOGI(kTag, "audio rate=%lu writes=%lu refill_overflows=%lu"
                     " decode_max_us=%lu sd_max_us=%lu feed_gap_max_us=%lu",
                     static_cast<unsigned long>(stats.sample_rate),
                     static_cast<unsigned long>(stats.writes),
                     static_cast<unsigned long>(stats.refill_overflows),
                     static_cast<unsigned long>(stats.max_decode_us),
                     static_cast<unsigned long>(stats.max_sd_read_us),
                     static_cast<unsigned long>(stats.max_feed_gap_us));
            return;
        }
        if (std::strcmp(temperature_command_, "PLAYER READ") == 0) {
            refresh_model_view();
            ESP_LOGI(kTag, "player page=%u control=%u library=%d cursor=%u state=%u mode=%u"
                     " index=%u count=%u loading=%d sd=%d available=%d alarm=%d reminder=%d confirmation=%d"
                     " elapsed=%lu total=%lu"
                     " volume=%u muted=%d dma_free=%u dma_largest=%u error=%s name=%s",
                     static_cast<unsigned>(state_.page), state_.player_control,
                     state_.player_library_view, state_.player_library_cursor,
                     state_.playback_state, state_.playback_mode, state_.playback_track_index,
                     state_.playback_track_count, state_.playback_loading, state_.playback_sd_online,
                     state_.playback_available, state_.alarm_ringing, state_.reminder_ringing,
                     state_.focus_completion_pending,
                     static_cast<unsigned long>(state_.playback_elapsed_seconds),
                     static_cast<unsigned long>(state_.playback_total_seconds),
                     state_.volume_percent, state_.muted,
                     static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DMA)),
                     static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_DMA)),
                     state_.playback_error, state_.playback_name);
            return;
        }
        if (std::strncmp(temperature_command_, "UI ", 3) == 0) {
            dormhub::board::InputAction action;
            const char* name = temperature_command_ + 3;
            if (std::strcmp(name, "NEXT") == 0) action = dormhub::board::InputAction::kNext;
            else if (std::strcmp(name, "PREVIOUS") == 0) action = dormhub::board::InputAction::kRotateLeft;
            else if (std::strcmp(name, "PRIMARY") == 0) action = dormhub::board::InputAction::kPrimary;
            else if (std::strcmp(name, "MENU") == 0) action = dormhub::board::InputAction::kMenu;
            else if (std::strcmp(name, "LONG") == 0) action = dormhub::board::InputAction::kVoiceStart;
            else return;
            dormhub::Event event{};
            event.type = dormhub::EventType::kInput;
            event.source = dormhub::EventSource::kInput;
            event.value_u32 = static_cast<uint32_t>(action);
            handle_event(event);
            return;
        }
        if (std::strcmp(temperature_command_, "TEMP READ") == 0) {
            sample_environment();
            report_temperature();
            return;
        }
        if (std::strncmp(temperature_command_, "TEMP CAL ", 9) != 0) return;
        char* end = nullptr;
        errno = 0;
        const long reference = std::strtol(temperature_command_ + 9, &end, 10);
        if (errno != 0 || end == temperature_command_ + 9 || *end != '\0' ||
            reference < -4000 || reference > 12500) {
            ESP_LOGW(kTag, "temperature calibration rejected: use TEMP CAL <centi-C>");
            return;
        }
        time_t now = 0;
        time(&now);
        const esp_err_t result = dormhub::environment::calibrate_temperature(
            static_cast<int32_t>(reference), now);
        if (result != ESP_OK) {
            ESP_LOGW(kTag, "temperature calibration failed: %s", esp_err_to_name(result));
            return;
        }
        sample_environment();
        dirty_ = true;
        ESP_LOGI(kTag, "temperature calibration saved reference_centi=%ld", reference);
        report_temperature();
    }

    void poll_temperature_console() {
        if (temperature_console_fd_ < 0) return;
        char input[64]{};
        const ssize_t count = read(temperature_console_fd_, input, sizeof(input));
        for (ssize_t i = 0; i < count; ++i) {
            const char value = input[i];
            if (value == '\r' || value == '\n') {
                if (!temperature_command_overflow_ && temperature_command_length_ > 0) {
                    temperature_command_[temperature_command_length_] = '\0';
                    handle_usb_command();
                }
                temperature_command_length_ = 0;
                temperature_command_overflow_ = false;
            } else if (value == '\b' || value == 127) {
                if (temperature_command_length_ > 0) --temperature_command_length_;
            } else if (value >= 32 && value < 127 && !temperature_command_overflow_) {
                if (temperature_command_length_ < sizeof(temperature_command_) - 1) {
                    temperature_command_[temperature_command_length_++] = value;
                } else {
                    temperature_command_overflow_ = true;
                }
            }
        }
    }

    void initialize_clock() {
        std::tm rtc{};
        std::tm build{};
        bool valid = false;
        const bool build_valid = parse_build_time(build);
        if (dormhub::board::read_rtc(rtc, valid) == ESP_OK && valid &&
            rtc.tm_year >= 120 && rtc.tm_mon >= 0 && rtc.tm_mon < 12) {
            const bool stale = build_valid && tm_to_epoch(rtc) + 300 < tm_to_epoch(build);
            if (stale) {
                ESP_LOGW(kTag, "RTC predates this firmware; advancing to build time");
                (void)dormhub::board::set_rtc(build);
                rtc = build;
            }
            sync_system_clock(rtc);
            state_.local_time = rtc;
            state_.time_valid = true;
            ESP_LOGI(kTag, "RTC restored %04d-%02d-%02d %02d:%02d:%02d",
                     rtc.tm_year + 1900, rtc.tm_mon + 1, rtc.tm_mday,
                     rtc.tm_hour, rtc.tm_min, rtc.tm_sec);
            return;
        }
        if (build_valid) {
            sync_system_clock(build);
            const esp_err_t write_result = dormhub::board::set_rtc(build);
            state_.local_time = build;
            state_.time_valid = write_result == ESP_OK;
            ESP_LOGW(kTag, "RTC invalid; initialized from firmware build time (%s)",
                     esp_err_to_name(write_result));
        }
    }

    void sync_system_clock(const std::tm& local) {
        const timeval tv{.tv_sec = tm_to_epoch(local), .tv_usec = 0};
        settimeofday(&tv, nullptr);
    }

    void sample_environment() {
        time_t now = 0;
        time(&now);
        if (dormhub::environment::sample(now) == ESP_OK) {
            const auto& reading = dormhub::environment::current();
            state_.temperature_centi_c = reading.temperature_centi_c;
            state_.humidity_centi_percent = reading.humidity_centi_percent;
            state_.dewpoint_centi_c = reading.dewpoint_centi_c;
            std::snprintf(state_.comfort, sizeof(state_.comfort), "%s",
                          dormhub::environment::comfort_text(reading.comfort));
            dormhub::environment::TrendPoint points[32]{};
            auto range = [&](uint32_t window, uint32_t bucket, int32_t& minimum,
                             int32_t& maximum) {
                const size_t count = dormhub::environment::trend(now, window, bucket,
                                                                 points, std::size(points));
                minimum = maximum = reading.temperature_centi_c;
                for (size_t i = 0; i < count; ++i) {
                    minimum = std::min(minimum, points[i].temperature_centi_c);
                    maximum = std::max(maximum, points[i].temperature_centi_c);
                }
            };
            range(24 * 60 * 60, 60 * 60, state_.temperature_24h_min,
                  state_.temperature_24h_max);
            range(7 * 24 * 60 * 60, 6 * 60 * 60, state_.temperature_7d_min,
                  state_.temperature_7d_max);
            state_.environment_valid = reading.valid;
        } else {
            state_.environment_valid = false;
        }
    }

    void sample_battery() {
        dormhub::board::BatteryReading reading{};
        if (dormhub::board::read_battery(reading) == ESP_OK) {
            state_.battery_mv = reading.millivolts;
            state_.battery_percent = reading.percent;
            state_.battery_valid = reading.valid;
        } else {
            state_.battery_valid = false;
        }
    }

    void tick(uint32_t elapsed) {
        if (dormhub::time_sync::tick(dormhub::web::station_connected())) {
            state_.time_valid = true;
            dirty_ = true;
        }
        time_t now = 0;
        time(&now);
        localtime_r(&now, &state_.local_time);
        // RTC seeds boot time; SNTP/phone corrections remain authoritative
        // while running, even if writing the external RTC temporarily fails.
        auto& model = dormhub::Model::instance();
        if (dormhub::scheduler::tick(now, state_.local_time)) {
            state_.alarm_ringing = true;
            state_.reminder_ringing = false;
            dormhub::audio::set_alarm(true);
            ESP_LOGI(kTag, "alarm triggered");
            dirty_ = true;
        }
        bool focus_active = false;
        if (model.lock() == ESP_OK) {
            focus_active = model.state().focus.status == dormhub::FocusStatus::kRunning ||
                           model.state().focus.status == dormhub::FocusStatus::kBreak;
            model.unlock();
        }
        if (dormhub::focus::tick(elapsed, now, state_.local_time)) {
            ESP_LOGI(kTag, "focus interval changed");
        }
        const auto power_state = dormhub::power::update(
            state_.battery_percent, state_.battery_valid, focus_active, state_.alarm_ringing);
        std::snprintf(state_.power_state, sizeof(state_.power_state), "%s",
                      dormhub::power::state_text(power_state));
        const int minute_key = state_.local_time.tm_yday * 1440 +
                               state_.local_time.tm_hour * 60 + state_.local_time.tm_min;
        if (minute_key != last_ui_minute_) {
            last_ui_minute_ = minute_key;
            dirty_ = true;
            if (focus_active && minute_key % 5 == 0) {
                esp_err_t save_result = model.lock();
                if (save_result == ESP_OK) {
                    save_result = model.save();
                    model.unlock();
                }
                if (save_result != ESP_OK) {
                    ESP_LOGW(kTag, "focus checkpoint failed: %s",
                             esp_err_to_name(save_result));
                }
            }
        }
        if (focus_active) dirty_ = true;
    }

    void handle_event(const dormhub::Event& event) {
        if (event.type == dormhub::EventType::kCourseReminder ||
            event.type == dormhub::EventType::kTaskReminder) {
            auto& model = dormhub::Model::instance();
            if (model.lock() == ESP_OK) {
                if (event.type == dormhub::EventType::kCourseReminder) {
                    time_t reminder_now = 0;
                    time(&reminder_now);
                    std::tm reminder_local{};
                    localtime_r(&reminder_now, &reminder_local);
                    auto occurrence = dormhub::academic::next_course(reminder_now, reminder_local);
                    if (!occurrence.valid || occurrence.course.id != event.flags) {
                        occurrence = dormhub::academic::current_course(reminder_now, reminder_local);
                    }
                    if (occurrence.valid && occurrence.course.id == event.flags) {
                        const auto& course = occurrence.course;
                        strlcpy(state_.reminder_title, course.name,
                                sizeof(state_.reminder_title));
                        std::snprintf(state_.reminder_detail, sizeof(state_.reminder_detail),
                                      "%02u:%02u 开始  单击关闭", course.start_minute / 60,
                                      course.start_minute % 60);
                    }
                } else if (event.flags < model.state().task_count) {
                    const auto& task = model.state().tasks[event.flags];
                    strlcpy(state_.reminder_title, task.title,
                            sizeof(state_.reminder_title));
                    std::snprintf(state_.reminder_detail, sizeof(state_.reminder_detail),
                                  "请及时处理  单击关闭");
                }
                model.unlock();
            }
            state_.reminder_ringing = true;
            dormhub::audio::set_alarm(true);
            dirty_ = true;
            return;
        }
        if (event.type == dormhub::EventType::kDailyContentUpdated ||
            event.type == dormhub::EventType::kPomodoroUpdated) {
            dirty_ = true;
            return;
        }
        if (event.type == dormhub::EventType::kStorageChanged) {
            (void)dormhub::audio::apply_settings();
            dirty_ = true;
            return;
        }
        if (event.type == dormhub::EventType::kWebCommand) {
            auto& model = dormhub::Model::instance();
            time_t now = 0;
            time(&now);
            switch (event.flags) {
                case 1: (void)model.toggle_next_task(); break;
                case 2: (void)model.create_or_cancel_quick_alarm(now); break;
                case 3: (void)dormhub::focus::toggle(); break;
                case 4: (void)dormhub::focus::configure(dormhub::focus::Preset::kTwentyFiveFive); break;
                case 5: (void)dormhub::focus::configure(dormhub::focus::Preset::kFiftyTen); break;
                case 6: (void)dormhub::focus::abandon(); break;
                case 7: (void)dormhub::storage::create_backup(state_.local_time); break;
                case 8: {
                    const time_t requested = static_cast<time_t>(event.value_u32);
                    std::tm local{};
                    localtime_r(&requested, &local);
                    sync_system_clock(local);
                    (void)dormhub::board::set_rtc(local);
                    state_.local_time = local;
                    state_.time_valid = true;
                    break;
                }
                case 9: {
                    auto settings = model.state().settings;
                    settings.softap_enabled = 1;
                    if (model.set_settings(settings) == ESP_OK) {
                        ESP_LOGI(kTag, "BLE requested SoftAP mode; restarting");
                        esp_restart();
                    }
                    break;
                }
                case 10: dormhub::daily::request_refresh(); break;
                default: break;
            }
            (void)dormhub::storage::sync_model_files();
            dirty_ = true;
            return;
        }
        if (event.type == dormhub::EventType::kVoiceCommand) {
            auto& model = dormhub::Model::instance();
            time_t now = 0;
            time(&now);
            switch (event.value_u32) {
                case 1: {
                    auto next = (static_cast<unsigned>(state_.page) + 1U) %
                                static_cast<unsigned>(dormhub::ui::Page::kCount);
                    if (next == static_cast<unsigned>(dormhub::ui::Page::kMusic)) ++next;
                    state_.page = static_cast<dormhub::ui::Page>(next);
                    break;
                }
                case 2:
                    state_.page = dormhub::ui::Page::kMusic;
                    player_navigation_.library = false;
                    player_navigation_.control = 0;
                    break;
                case 3: (void)dormhub::focus::toggle(); break;
                case 4: (void)dormhub::focus::toggle(); break;
                case 5: (void)dormhub::focus::abandon(); break;
                case 6: (void)model.create_or_cancel_quick_alarm(now); break;
                case 7:
                    dormhub::scheduler::dismiss();
                    dormhub::audio::set_alarm(false);
                    state_.alarm_ringing = false;
                    break;
                case 8: (void)model.toggle_next_task(); break;
                case 9:
                case 10: {
                    if (model.lock() == ESP_OK) {
                        auto settings = model.state().settings;
                        model.unlock();
                        settings.muted = event.value_u32 == 9;
                        (void)model.set_settings(settings);
                        (void)dormhub::audio::apply_settings();
                    }
                    break;
                }
                case 11: (void)dormhub::storage::create_backup(state_.local_time); break;
                default: break;
            }
            ESP_LOGI(kTag, "voice command: %s",
                     dormhub::voice::command_text(static_cast<int>(event.value_u32)));
            (void)dormhub::storage::sync_model_files();
            dirty_ = true;
            return;
        }
        if (event.type != dormhub::EventType::kInput) return;
        dormhub::power::notify_activity();
        const auto action = static_cast<dormhub::board::InputAction>(event.value_u32);
        auto& model = dormhub::Model::instance();
        if (state_.alarm_ringing) {
            if (action == dormhub::board::InputAction::kNext) {
                time_t now = 0;
                time(&now);
                (void)dormhub::scheduler::snooze(now);
                state_.alarm_ringing = false;
                dormhub::audio::set_alarm(false);
            } else if (action == dormhub::board::InputAction::kMenu ||
                       action == dormhub::board::InputAction::kVoiceStart ||
                       action == dormhub::board::InputAction::kPrimary) {
                dormhub::scheduler::dismiss();
                state_.alarm_ringing = false;
                dormhub::audio::set_alarm(false);
            }
            dirty_ = true;
            return;
        }
        if (state_.reminder_ringing) {
            dormhub::scheduler::dismiss_reminder();
            state_.reminder_ringing = false;
            dormhub::audio::set_alarm(false);
            dirty_ = true;
            return;
        }
        if (action == dormhub::board::InputAction::kVoiceStart) {
            if (state_.page == dormhub::ui::Page::kMusic) {
                state_.page = dormhub::ui::Page::kHome;
                player_navigation_.library = false;
                dirty_ = true;
                return;
            }
            (void)dormhub::voice::start_push_to_talk();
            dirty_ = true;
            return;
        }
        if (action == dormhub::board::InputAction::kVoiceStop) {
            dormhub::voice::stop_push_to_talk();
            dirty_ = true;
            return;
        }
        if (state_.focus_completion_pending &&
            (action == dormhub::board::InputAction::kPrimary ||
             action == dormhub::board::InputAction::kNext)) {
            (void)model.confirm_focus_task(action == dormhub::board::InputAction::kPrimary);
            state_.page = dormhub::ui::Page::kFocus;
            dirty_ = true;
            return;
        }
        if (state_.page == dormhub::ui::Page::kMusic) {
            if (action == dormhub::board::InputAction::kPrimary ||
                action == dormhub::board::InputAction::kRotaryPress) {
                execute_player_control();
                player_error_at_us_ = esp_timer_get_time();
            }
            else if (action == dormhub::board::InputAction::kNext ||
                     action == dormhub::board::InputAction::kRotateRight ||
                     action == dormhub::board::InputAction::kRotateLeft) {
                player_navigation_.move(action != dormhub::board::InputAction::kRotateLeft,
                    dormhub::player::status().track_count,
                    static_cast<uint8_t>(dormhub::ui::PlayerControl::kCount));
            } else if (action == dormhub::board::InputAction::kMenu ||
                       action == dormhub::board::InputAction::kRotaryLongPress) {
                state_.page = dormhub::ui::Page::kHome;
                player_navigation_.library = false;
            }
            dirty_ = true;
            return;
        }
        if (action == dormhub::board::InputAction::kPrimary) {
            if (state_.page == dormhub::ui::Page::kHome) {
                state_.page = dormhub::ui::Page::kMusic;
                player_navigation_.library = false;
                player_navigation_.control = 0;
            } else if (state_.page == dormhub::ui::Page::kTasks) {
                uint8_t task_id = 0;
                if (model.lock() == ESP_OK) {
                    const int index = model.next_task_index();
                    if (index >= 0) task_id = model.state().tasks[index].id;
                    model.unlock();
                }
                if (task_id != 0) {
                    const esp_err_t result = model.start_task_focus(task_id);
                    if (result != ESP_OK) ESP_LOGW(kTag, "task focus start: %s", esp_err_to_name(result));
                    state_.page = dormhub::ui::Page::kFocus;
                }
            } else if (state_.page == dormhub::ui::Page::kTools) {
                time_t now = 0;
                time(&now);
                (void)model.create_or_cancel_quick_alarm(now);
            } else if (state_.page == dormhub::ui::Page::kFocus) {
                (void)dormhub::focus::toggle();
            } else if (state_.page == dormhub::ui::Page::kTimetable) {
                if (model.lock() == ESP_OK) {
                    const uint16_t count = state_.schedule_count;
                    if (schedule_overview_ && count > 0) {
                        schedule_overview_ = false;
                        selected_course_ = state_.schedule_default_position;
                        schedule_detail_steps_ = 1;
                    } else if (!schedule_overview_ && count > 0 &&
                               schedule_detail_steps_ < count) {
                        selected_course_ = (selected_course_ + 1U) % count;
                        ++schedule_detail_steps_;
                    } else {
                        schedule_overview_ = true;
                        selected_course_ = 0;
                    }
                    model.unlock();
                }
            } else if (state_.page == dormhub::ui::Page::kReader &&
                       state_.reader_file[0] != '\0') {
                uint32_t next_offset = 0;
                bool eof = false;
                if (dormhub::storage::read_page(state_.reader_file, state_.reader_offset,
                                                state_.reader_excerpt,
                                                sizeof(state_.reader_excerpt),
                                                &next_offset, &eof) == ESP_OK) {
                    state_.reader_offset = eof ? 0 : next_offset;
                    (void)model.set_reader_progress(state_.reader_file,
                                                    state_.reader_offset);
                }
            } else if (state_.page == dormhub::ui::Page::kDaily) {
                state_.daily_view = static_cast<uint8_t>((state_.daily_view + 1U) % 3U);
            } else if (state_.page == dormhub::ui::Page::kSettings) {
                if (model.lock() == ESP_OK) {
                    auto settings = model.state().settings;
                    model.unlock();
                    settings.muted = settings.muted == 0;
                    (void)model.set_settings(settings);
                    (void)dormhub::audio::apply_settings();
                }
            }
        } else if (action == dormhub::board::InputAction::kNext) {
            auto next = (static_cast<unsigned>(state_.page) + 1U) %
                        static_cast<unsigned>(dormhub::ui::Page::kCount);
            // Music uses single-click to select a control. Enter it explicitly
            // from Overview with double-click so page cycling can always exit.
            if (next == static_cast<unsigned>(dormhub::ui::Page::kMusic)) ++next;
            state_.page = static_cast<dormhub::ui::Page>(next);
            if (state_.page == dormhub::ui::Page::kTimetable) schedule_overview_ = true;
        } else if (action == dormhub::board::InputAction::kMenu) {
            if (state_.page == dormhub::ui::Page::kFocus) (void)dormhub::focus::abandon();
            state_.page = dormhub::ui::Page::kMusic;
            player_navigation_.library = false;
            player_navigation_.control = 0;
        }
        dirty_ = true;
    }

    void refresh_model_view() {
        auto& model = dormhub::Model::instance();
        if (model.lock() != ESP_OK) return;
        const auto& persistent = model.state();
        const time_t now = tm_to_epoch(state_.local_time);
        state_.semester_week = model.semester_week(now);
        const auto current = dormhub::academic::current_course(now, state_.local_time);
        const auto next = current.valid ? current :
            dormhub::academic::next_course(now, state_.local_time);
        state_.course_valid = next.valid;
        state_.course_is_current = current.valid;
        if (next.valid) {
            const auto& course = next.course;
            std::snprintf(state_.course_name, sizeof(state_.course_name), "%s", course.name);
            std::snprintf(state_.course_room, sizeof(state_.course_room), "%s", course.room);
            state_.course_start_minute = course.start_minute;
            state_.course_end_minute = course.end_minute;
            state_.course_countdown_minutes = current.valid
                ? static_cast<int32_t>((current.end_epoch - now + 59) / 60)
                : std::max<int32_t>(0, next.minutes_until);
        } else {
            state_.course_name[0] = '\0';
            state_.course_room[0] = '\0';
            state_.course_countdown_minutes = 0;
        }
        auto date = state_.local_time;
        date.tm_hour = date.tm_min = date.tm_sec = 0;
        const time_t today = tm_to_epoch(date);
        const size_t tomorrow_count = dormhub::academic::day_courses(
            persistent, today + 86400, day_courses_, dormhub::academic::kMaxDayCourses);
        state_.tomorrow_course_count = static_cast<uint16_t>(tomorrow_count);
        state_.tomorrow_course_name[0] = '\0';
        if (tomorrow_count > 0) {
            const auto& first = day_courses_[0].course;
            std::snprintf(state_.tomorrow_course_name, sizeof(state_.tomorrow_course_name),
                          "%s", first.name);
            state_.tomorrow_course_start_minute = first.start_minute;
        }
        const time_t monday = today - ((date.tm_wday + 6) % 7) * 86400;
        state_.schedule_count = 0;
        state_.schedule_default_position = 0;
        bool default_course_selected = false;
        state_.schedule_overview_mode = schedule_overview_;
        state_.schedule_current_valid = false;
        state_.schedule_extra_count = 0;
        dormhub::academic::CourseOccurrence first_course{};
        std::memset(state_.schedule_subjects, 0, sizeof(state_.schedule_subjects));
        for (uint8_t display_day = 0; display_day < 7; ++display_day) {
            const time_t actual_date = monday + display_day * 86400;
            std::tm day_local{};
            localtime_r(&actual_date, &day_local);
            const size_t count = dormhub::academic::day_courses(
                persistent, actual_date, day_courses_, dormhub::academic::kMaxDayCourses);
            if (display_day < dormhub::ui::kTimetableDays) {
                constexpr const char* day_names[]{"一", "二", "三", "四", "五", "六", "日"};
                std::snprintf(state_.schedule_day_labels[display_day],
                              sizeof(state_.schedule_day_labels[display_day]), "%d/%d%s",
                              day_local.tm_mon + 1, day_local.tm_mday, day_names[display_day]);
            }
            for (size_t i = 0; i < count; ++i) {
                const auto& occurrence = day_courses_[i];
                const auto& course = occurrence.course;
                if (!first_course.valid) first_course = occurrence;
                if (!default_course_selected &&
                    ((current.valid && occurrence.start_epoch == current.start_epoch &&
                      occurrence.end_epoch == current.end_epoch && course.id == current.course.id) ||
                     occurrence.start_epoch >= now)) {
                    state_.schedule_default_position = state_.schedule_count + i;
                    default_course_selected = true;
                }
                const int slot = dormhub::ui::timetable_slot(course.start_minute, course.end_minute);
                if (slot >= 0 && display_day < dormhub::ui::kTimetableDays) {
                    auto& cell = state_.schedule_subjects[slot][display_day];
                    if (cell[0] == '\0') utf8_prefix(course.name, cell, sizeof(cell), 4);
                    else { std::snprintf(cell, sizeof(cell), "多门详看"); ++state_.schedule_extra_count; }
                    if (current.valid && occurrence.start_epoch == current.start_epoch &&
                        occurrence.end_epoch == current.end_epoch && course.id == current.course.id) {
                        state_.schedule_current_valid = true;
                        state_.schedule_current_row = slot;
                        state_.schedule_current_day = display_day;
                    }
                } else ++state_.schedule_extra_count;
                if (state_.schedule_count + i == selected_course_) {
                    std::snprintf(state_.schedule_name, sizeof(state_.schedule_name), "%s", course.name);
                    std::snprintf(state_.schedule_room, sizeof(state_.schedule_room), "%s", course.room);
                    state_.schedule_start_minute = course.start_minute;
                    state_.schedule_end_minute = course.end_minute;
                    state_.schedule_weekday = course.weekday;
                    state_.schedule_date = actual_date;
                    state_.schedule_temporary_change = occurrence.temporary_change;
                }
            }
            state_.schedule_count += static_cast<uint16_t>(count);
        }
        if (selected_course_ >= state_.schedule_count) {
            selected_course_ = 0;
            if (first_course.valid) {
                const auto& course = first_course.course;
                std::snprintf(state_.schedule_name, sizeof(state_.schedule_name), "%s", course.name);
                std::snprintf(state_.schedule_room, sizeof(state_.schedule_room), "%s", course.room);
                state_.schedule_start_minute = course.start_minute;
                state_.schedule_end_minute = course.end_minute;
                state_.schedule_weekday = course.weekday;
                state_.schedule_date = first_course.start_epoch - course.start_minute * 60;
                state_.schedule_temporary_change = first_course.temporary_change;
            }
        }
        state_.schedule_position = selected_course_;
        state_.open_tasks = 0;
        for (uint8_t i = 0; i < persistent.task_count; ++i) {
            if (persistent.tasks[i].status == dormhub::TaskStatus::kOpen &&
                persistent.tasks[i].completed == 0) ++state_.open_tasks;
        }
        const int task_index = model.next_task_index();
        if (task_index >= 0) {
            const auto& task = persistent.tasks[task_index];
            std::snprintf(state_.task_title, sizeof(state_.task_title), "%s", task.title);
            constexpr const char* task_types[]{"待办", "作业", "考试", "日程"};
            const auto type = static_cast<unsigned>(task.type);
            std::snprintf(state_.task_type, sizeof(state_.task_type), "%s",
                          type < 4 ? task_types[type] : "任务");
            state_.task_due_epoch = task.due_epoch;
        } else {
            state_.task_title[0] = '\0';
            state_.task_type[0] = '\0';
            state_.task_due_epoch = 0;
        }
        state_.exam_valid = false;
        int64_t nearest_exam = 0;
        for (uint8_t i = 0; i < persistent.task_count; ++i) {
            const auto& task = persistent.tasks[i];
            if (task.type != dormhub::TaskType::kExam ||
                task.status != dormhub::TaskStatus::kOpen || task.due_epoch <= now) continue;
            if (nearest_exam == 0 || task.due_epoch < nearest_exam) {
                nearest_exam = task.due_epoch;
                std::snprintf(state_.exam_title, sizeof(state_.exam_title), "%s", task.title);
                state_.exam_valid = true;
            }
        }
        state_.exam_days = state_.exam_valid
                               ? static_cast<int16_t>((nearest_exam - now + 86399) / 86400)
                               : 0;
        state_.alarm_count = 0;
        for (uint8_t i = 0; i < persistent.alarm_count; ++i) {
            if (persistent.alarms[i].enabled != 0) ++state_.alarm_count;
        }
        state_.quick_alarm_enabled = false;
        state_.quick_alarm_epoch = 0;
        for (uint8_t i = 0; i < persistent.alarm_count; ++i) {
            if (std::strcmp(persistent.alarms[i].title, "快速闹钟") == 0) {
                state_.quick_alarm_enabled = persistent.alarms[i].enabled != 0;
                state_.quick_alarm_epoch = persistent.alarms[i].one_shot_epoch;
                break;
            }
        }
        state_.focus_remaining_seconds = persistent.focus.remaining_seconds;
        state_.focus_today_seconds = persistent.focus.today_focus_seconds;
        state_.focus_cycles = persistent.focus.completed_cycles;
        state_.focus_status = static_cast<uint8_t>(persistent.focus.status);
        std::snprintf(state_.focus_subject, sizeof(state_.focus_subject), "%s",
                      persistent.focus.subject);
        state_.focus_completion_pending = persistent.focus.pending_task_id != 0;
        state_.focus_task_title[0] = '\0';
        const int focus_task = model.task_index_by_id(persistent.focus.pending_task_id);
        if (focus_task >= 0) {
            std::snprintf(state_.focus_task_title, sizeof(state_.focus_task_title), "%s",
                          persistent.tasks[focus_task].title);
        }
        state_.open_dorm_items = 0;
        state_.dorm_title[0] = '\0';
        for (uint8_t i = 0; i < persistent.dorm_item_count; ++i) {
            if (persistent.dorm_items[i].completed != 0) continue;
            if (state_.dorm_title[0] == '\0') {
                std::snprintf(state_.dorm_title, sizeof(state_.dorm_title), "%s",
                              persistent.dorm_items[i].title);
            }
            ++state_.open_dorm_items;
        }
        state_.volume_percent = persistent.settings.volume_percent;
        state_.muted = persistent.settings.muted != 0;
        state_.do_not_disturb = persistent.settings.do_not_disturb != 0;
        state_.softap_enabled = persistent.settings.softap_enabled != 0;
        state_.microphone_active = dormhub::voice::listening();
        dormhub::daily::Content daily{};
        dormhub::daily::current(daily);
        std::snprintf(state_.daily_quote, sizeof(state_.daily_quote), "%s", daily.quote);
        std::snprintf(state_.daily_quote_source, sizeof(state_.daily_quote_source), "%s",
                      daily.quote_source);
        std::snprintf(state_.daily_poem_title, sizeof(state_.daily_poem_title), "%s",
                      daily.poem_title);
        std::snprintf(state_.daily_poem_author, sizeof(state_.daily_poem_author), "%s",
                      daily.poem_author);
        std::snprintf(state_.daily_poem, sizeof(state_.daily_poem), "%s", daily.poem);
        std::snprintf(state_.daily_english, sizeof(state_.daily_english), "%s", daily.english);
        std::snprintf(state_.daily_english_author, sizeof(state_.daily_english_author), "%s",
                      daily.english_author);
        std::snprintf(state_.daily_translation, sizeof(state_.daily_translation), "%s",
                      daily.translation);
        state_.daily_online = daily.online;
        state_.daily_refreshing = dormhub::daily::refreshing();
        std::snprintf(state_.softap_ssid, sizeof(state_.softap_ssid), "%s",
                      dormhub::web::access_point_ssid());
        std::snprintf(state_.web_password, sizeof(state_.web_password), "%s",
                      persistent.settings.web_password);
        state_.ble_passkey = dormhub::ble::pairing_passkey();
        std::snprintf(state_.power_state, sizeof(state_.power_state), "%s",
                      dormhub::power::state_text(dormhub::power::current()));
        if (state_.reader_file[0] == '\0') {
            dormhub::storage::ReaderEntry entries[1]{};
            if (dormhub::storage::list_reader_files(entries, 1) > 0) {
                std::snprintf(state_.reader_file, sizeof(state_.reader_file), "%s", entries[0].name);
                state_.reader_offset = std::strcmp(persistent.reader.recent_path,
                                                   entries[0].name) == 0
                                           ? persistent.reader.byte_offset : 0;
            }
        }
        model.unlock();
        refresh_player_view();
        if (state_.reader_file[0] != '\0' && state_.reader_excerpt[0] == '\0') {
            uint32_t next_offset = 0;
            bool eof = false;
            (void)dormhub::storage::read_page(state_.reader_file, state_.reader_offset,
                                              state_.reader_excerpt,
                                              sizeof(state_.reader_excerpt),
                                              &next_offset, &eof);
        }
    }

    dormhub::ui::DashboardState state_{};
    dormhub::PlayerNavigation player_navigation_{};
    esp_err_t player_user_error_{ESP_OK};
    int64_t player_error_at_us_{};
    bool dirty_{true};
    int temperature_console_fd_{-1};
    char temperature_command_[48]{};
    size_t temperature_command_length_{0};
    bool temperature_command_overflow_{false};
    int last_ui_minute_{-1};
    uint16_t selected_course_{0};
    uint16_t schedule_detail_steps_{0};
    bool schedule_overview_{true};
    dormhub::academic::CourseOccurrence* day_courses_{nullptr};
};

}  // namespace

extern "C" void app_main(void) {
    ESP_LOGI(kTag, "DormHub full firmware booting");
    auto& event_bus = dormhub::EventBus::instance();
    ESP_ERROR_CHECK(event_bus.initialize());
    const esp_err_t platform_result = dormhub::initialize_platform();
    if (platform_result != ESP_OK) {
        ESP_LOGE(kTag, "platform NVS unavailable; starting offline recovery UI: %s",
                 esp_err_to_name(platform_result));
    }
    Application application;
    ESP_ERROR_CHECK(application.initialize());
    ESP_LOGI(kTag, "DormHub ready: UI/domain/audio/voice/Web/BLE/OTA");
    application.run();
}
