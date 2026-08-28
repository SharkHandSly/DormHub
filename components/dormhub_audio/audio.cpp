#include "dormhub/audio.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "codec_board.h"
#include "codec_init.h"
#include "dormhub/board.hpp"
#include "dormhub/model.hpp"
#include "esp_codec_dev.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_SIMD
#include "dr_mp3.h"

namespace dormhub::audio {
namespace {

constexpr char kTag[] = "audio";
esp_codec_dev_handle_t s_playback;
esp_codec_dev_handle_t s_record;
volatile bool s_alarm;
volatile bool s_microphone;
volatile bool s_file_playback;
volatile bool s_stop_playback;
bool s_available;
SemaphoreHandle_t s_playback_mutex;
int16_t* s_alarm_tone;
constexpr size_t kAlarmFrames = 1600;

bool lock_playback(TickType_t timeout = pdMS_TO_TICKS(2000)) {
    return s_playback_mutex != nullptr && xSemaphoreTake(s_playback_mutex, timeout) == pdTRUE;
}

void unlock_playback() { xSemaphoreGive(s_playback_mutex); }

int configured_volume() {
    Model& model = Model::instance();
    if (model.lock() != ESP_OK) return 0;
    const int volume = model.state().settings.muted != 0 ? 0
                                                        : model.state().settings.volume_percent;
    model.unlock();
    return std::clamp(volume, 0, 100);
}

bool quiet_now() {
    Model& model = Model::instance();
    if (model.lock() != ESP_OK) return true;
    const auto settings = model.state().settings;
    model.unlock();
    if (settings.muted != 0 || settings.do_not_disturb != 0) return true;
    time_t now = 0;
    time(&now);
    std::tm local{};
    localtime_r(&now, &local);
    const uint16_t minute = static_cast<uint16_t>(local.tm_hour * 60 + local.tm_min);
    if (settings.quiet_start_minute == settings.quiet_end_minute) return false;
    if (settings.quiet_start_minute < settings.quiet_end_minute) {
        return minute >= settings.quiet_start_minute && minute < settings.quiet_end_minute;
    }
    return minute >= settings.quiet_start_minute || minute < settings.quiet_end_minute;
}

void alarm_task(void*) {
    for (size_t frame = 0; frame < kAlarmFrames; ++frame) {
        const int16_t sample = ((frame / 18) & 1U) == 0 ? 9000 : -9000;
        s_alarm_tone[frame * 2] = sample;
        s_alarm_tone[frame * 2 + 1] = sample;
    }
    bool was_active = false;
    int ramp_volume = 10;
    while (true) {
        if (s_alarm && s_available && !quiet_now()) {
            if (!lock_playback(pdMS_TO_TICKS(250))) {
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            if (!was_active) {
                ramp_volume = std::min(10, configured_volume());
                (void)esp_codec_dev_set_out_vol(s_playback, ramp_volume);
                (void)esp_codec_dev_set_out_mute(s_playback, false);
            }
            (void)esp_codec_dev_write(s_playback, s_alarm_tone,
                                      kAlarmFrames * 2 * sizeof(*s_alarm_tone));
            ramp_volume = std::min(configured_volume(), ramp_volume + 10);
            (void)esp_codec_dev_set_out_vol(s_playback, ramp_volume);
            unlock_playback();
            was_active = true;
            vTaskDelay(pdMS_TO_TICKS(150));
        } else {
            if (was_active) (void)apply_settings();
            was_active = false;
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
}

struct WavHeader {
    char riff[4];
    uint32_t size;
    char wave[4];
    char fmt[4];
    uint32_t fmt_size;
    uint16_t format;
    uint16_t channels;
    uint32_t sample_rate;
    uint32_t byte_rate;
    uint16_t block_align;
    uint16_t bits;
};

}  // namespace

esp_err_t initialize() {
    s_playback_mutex = xSemaphoreCreateMutex();
    if (s_playback_mutex == nullptr) return ESP_ERR_NO_MEM;
    set_codec_board_type("S3_RLCD_4_2");
    codec_init_cfg_t config{
        .in_mode = CODEC_I2S_MODE_STD,
        .out_mode = CODEC_I2S_MODE_STD,
        .in_use_tdm = false,
        .reuse_dev = false,
    };
    if (init_codec(&config) != 0) return ESP_FAIL;
    s_playback = get_playback_handle();
    s_record = get_record_handle();
    if (s_playback == nullptr || s_record == nullptr) return ESP_ERR_NOT_FOUND;
    esp_codec_dev_sample_info_t playback_info{
        .bits_per_sample = 16, .channel = 2, .channel_mask = 0,
        .sample_rate = 16000, .mclk_multiple = 0,
    };
    esp_codec_dev_sample_info_t record_info{
        .bits_per_sample = 16, .channel = 2, .channel_mask = 0,
        .sample_rate = 16000, .mclk_multiple = 0,
    };
    if (esp_codec_dev_open(s_playback, &playback_info) != ESP_CODEC_DEV_OK ||
        esp_codec_dev_open(s_record, &record_info) != ESP_CODEC_DEV_OK) return ESP_FAIL;
    s_available = true;
    (void)apply_settings();
    // A 100 ms stereo tone is 6.4 KiB, larger than this task's entire stack.
    // Keep it in DMA-capable heap storage for the lifetime of the audio service.
    s_alarm_tone = static_cast<int16_t*>(heap_caps_calloc(
        kAlarmFrames * 2, sizeof(*s_alarm_tone), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (s_alarm_tone == nullptr) {
        s_available = false;
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(alarm_task, "dormhub_audio", 4096, nullptr, 5, nullptr) != pdPASS) {
        heap_caps_free(s_alarm_tone);
        s_alarm_tone = nullptr;
        s_available = false;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(kTag, "ES8311 speaker and ES7210 dual microphone ready");
    return ESP_OK;
}

bool available() { return s_available; }

esp_err_t apply_settings() {
    if (!s_available && s_playback == nullptr) return ESP_ERR_INVALID_STATE;
    Model& model = Model::instance();
    if (model.lock() != ESP_OK) return ESP_ERR_TIMEOUT;
    const int volume = model.state().settings.volume_percent;
    const bool muted = model.state().settings.muted != 0;
    model.unlock();
    if (!lock_playback()) return ESP_ERR_TIMEOUT;
    if (esp_codec_dev_set_out_vol(s_playback, std::clamp(volume, 0, 100)) != ESP_CODEC_DEV_OK) {
        unlock_playback();
        return ESP_FAIL;
    }
    const esp_err_t result = esp_codec_dev_set_out_mute(s_playback, muted) == ESP_CODEC_DEV_OK
                                 ? ESP_OK : ESP_FAIL;
    unlock_playback();
    return result;
}

void set_alarm(bool active) { s_alarm = active; }
bool alarm_active() { return s_alarm; }

esp_err_t play_wav(const char* relative_path) {
    if (!s_available || relative_path == nullptr || std::strstr(relative_path, "..") != nullptr)
        return ESP_ERR_INVALID_ARG;
    char path[224]{};
    std::snprintf(path, sizeof(path), "/sdcard/assets/audio/%s", relative_path);
    if (board::sd_lock(2000) != ESP_OK) return ESP_ERR_TIMEOUT;
    FILE* file = std::fopen(path, "rb");
    if (file == nullptr) { board::sd_unlock(); return ESP_ERR_NOT_FOUND; }
    WavHeader header{};
    bool valid = std::fread(&header, 1, sizeof(header), file) == sizeof(header) &&
                 std::memcmp(header.riff, "RIFF", 4) == 0 &&
                 std::memcmp(header.wave, "WAVE", 4) == 0 && header.format == 1 &&
                 header.bits == 16 && (header.channels == 1 || header.channels == 2);
    if (!valid) { std::fclose(file); board::sd_unlock(); return ESP_ERR_NOT_SUPPORTED; }
    if (header.fmt_size > 16 && std::fseek(file, header.fmt_size - 16, SEEK_CUR) != 0) {
        std::fclose(file); board::sd_unlock(); return ESP_FAIL;
    }
    bool data_found = false;
    while (!data_found) {
        char id[4]{};
        uint32_t chunk_size = 0;
        if (std::fread(id, 1, sizeof(id), file) != sizeof(id) ||
            std::fread(&chunk_size, 1, sizeof(chunk_size), file) != sizeof(chunk_size)) break;
        if (std::memcmp(id, "data", 4) == 0) data_found = true;
        else if (std::fseek(file, chunk_size + (chunk_size & 1U), SEEK_CUR) != 0) break;
    }
    if (!data_found) { std::fclose(file); board::sd_unlock(); return ESP_ERR_INVALID_RESPONSE; }
    esp_codec_dev_sample_info_t info{
        .bits_per_sample = 16, .channel = static_cast<uint8_t>(header.channels),
        .channel_mask = 0, .sample_rate = header.sample_rate, .mclk_multiple = 0,
    };
    if (!lock_playback()) { std::fclose(file); board::sd_unlock(); return ESP_ERR_TIMEOUT; }
    (void)esp_codec_dev_close(s_playback);
    if (esp_codec_dev_open(s_playback, &info) != ESP_CODEC_DEV_OK) {
        unlock_playback();
        std::fclose(file); board::sd_unlock(); return ESP_FAIL;
    }
    unlock_playback();
    s_stop_playback = false;
    s_file_playback = true;
    uint8_t buffer[2048];
    while (!s_alarm && !s_stop_playback) {
        const size_t read = std::fread(buffer, 1, sizeof(buffer), file);
        if (read == 0) break;
        if (!lock_playback()) break;
        const bool ok = esp_codec_dev_write(s_playback, buffer, read) == ESP_CODEC_DEV_OK;
        unlock_playback();
        if (!ok) break;
    }
    std::fclose(file);
    board::sd_unlock();
    if (!lock_playback()) { s_file_playback = false; return ESP_ERR_TIMEOUT; }
    (void)esp_codec_dev_close(s_playback);
    info = {.bits_per_sample = 16, .channel = 2, .channel_mask = 0,
            .sample_rate = 16000, .mclk_multiple = 0};
    const esp_err_t result = esp_codec_dev_open(s_playback, &info) == ESP_CODEC_DEV_OK
                                 ? ESP_OK : ESP_FAIL;
    unlock_playback();
    s_file_playback = false;
    return result;
}

esp_err_t play_mp3(const char* relative_path) {
    if (!s_available || relative_path == nullptr || std::strstr(relative_path, "..") != nullptr)
        return ESP_ERR_INVALID_ARG;
    char path[224]{};
    std::snprintf(path, sizeof(path), "/sdcard/assets/audio/%s", relative_path);
    if (board::sd_lock(2000) != ESP_OK) return ESP_ERR_TIMEOUT;
    drmp3 decoder{};
    if (!drmp3_init_file(&decoder, path, nullptr)) {
        board::sd_unlock();
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (decoder.channels == 0 || decoder.channels > 2 || decoder.sampleRate == 0) {
        drmp3_uninit(&decoder);
        board::sd_unlock();
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_codec_dev_sample_info_t info{
        .bits_per_sample = 16, .channel = static_cast<uint8_t>(decoder.channels),
        .channel_mask = 0, .sample_rate = decoder.sampleRate, .mclk_multiple = 0,
    };
    if (!lock_playback()) { drmp3_uninit(&decoder); board::sd_unlock(); return ESP_ERR_TIMEOUT; }
    (void)esp_codec_dev_close(s_playback);
    if (esp_codec_dev_open(s_playback, &info) != ESP_CODEC_DEV_OK) {
        unlock_playback();
        drmp3_uninit(&decoder);
        board::sd_unlock();
        return ESP_FAIL;
    }
    unlock_playback();
    s_stop_playback = false;
    s_file_playback = true;
    int16_t pcm[1152 * 2];
    while (!s_alarm && !s_stop_playback) {
        const drmp3_uint64 frames = drmp3_read_pcm_frames_s16(&decoder, 1152, pcm);
        if (frames == 0) break;
        if (!lock_playback()) break;
        const bool ok = esp_codec_dev_write(s_playback, pcm,
                static_cast<int>(frames * decoder.channels * sizeof(int16_t))) == ESP_CODEC_DEV_OK;
        unlock_playback();
        if (!ok) break;
    }
    drmp3_uninit(&decoder);
    board::sd_unlock();
    if (!lock_playback()) { s_file_playback = false; return ESP_ERR_TIMEOUT; }
    (void)esp_codec_dev_close(s_playback);
    info = {.bits_per_sample = 16, .channel = 2, .channel_mask = 0,
            .sample_rate = 16000, .mclk_multiple = 0};
    const esp_err_t result = esp_codec_dev_open(s_playback, &info) == ESP_CODEC_DEV_OK
                                 ? ESP_OK : ESP_FAIL;
    unlock_playback();
    s_file_playback = false;
    return result;
}

void stop_playback() { s_stop_playback = true; }
bool playback_active() { return s_file_playback; }

esp_err_t begin_capture() {
    if (!s_available || s_microphone) return ESP_ERR_INVALID_STATE;
    s_microphone = true;
    return ESP_OK;
}

esp_err_t read_capture(void* samples, size_t bytes) {
    if (!s_microphone || samples == nullptr || bytes == 0) return ESP_ERR_INVALID_STATE;
    return esp_codec_dev_read(s_record, samples, bytes) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

void end_capture() { s_microphone = false; }
bool microphone_active() { return s_microphone; }

}  // namespace dormhub::audio
