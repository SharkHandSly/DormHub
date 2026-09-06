#include "dormhub/audio.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>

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
#define DR_MP3_NO_STDIO
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wframe-larger-than="
#include "dr_mp3.h"
#pragma GCC diagnostic pop

namespace dormhub::audio {
namespace {

constexpr char kTag[] = "audio";
esp_codec_dev_handle_t s_playback;
esp_codec_dev_handle_t s_record;
std::atomic_bool s_alarm{false};
std::atomic_bool s_microphone{false};
std::atomic_bool s_file_playback{false};
std::atomic_bool s_stop_playback{false};
std::atomic_bool s_available{false};
SemaphoreHandle_t s_playback_mutex;
int16_t* s_alarm_tone;
constexpr size_t kAlarmFrames = 1600;

esp_codec_dev_sample_info_t default_audio_info() {
    return {.bits_per_sample = 16, .channel = 2, .channel_mask = 0,
            .sample_rate = 16000, .mclk_multiple = 0};
}

bool supported_sample_rate(uint32_t rate) {
    return rate == 8000 || rate == 11025 || rate == 16000 || rate == 22050 ||
           rate == 32000 || rate == 44100 || rate == 48000;
}

bool restore_default_playback_locked() {
    esp_codec_dev_sample_info_t info = default_audio_info();
    const bool restored = esp_codec_dev_open(s_playback, &info) == ESP_CODEC_DEV_OK;
    if (!restored) s_available = false;
    return restored;
}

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
        if (s_alarm && !s_microphone && !s_file_playback && s_available && !quiet_now()) {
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

struct LockedAudioFile {
    FILE* file;
    esp_err_t error{ESP_OK};
};

size_t locked_mp3_read(void* user, void* output, size_t bytes) {
    auto* source = static_cast<LockedAudioFile*>(user);
    if (source == nullptr || source->file == nullptr) return 0;
    if (board::sd_lock(2000) != ESP_OK) {
        source->error = ESP_ERR_TIMEOUT;
        return 0;
    }
    const size_t read = std::fread(output, 1, bytes, source->file);
    if (read < bytes && std::ferror(source->file) != 0) source->error = ESP_FAIL;
    board::sd_unlock();
    return read;
}

drmp3_bool32 locked_mp3_seek(void* user, int offset, drmp3_seek_origin origin) {
    auto* source = static_cast<LockedAudioFile*>(user);
    if (source == nullptr || source->file == nullptr) return false;
    if (board::sd_lock(2000) != ESP_OK) {
        source->error = ESP_ERR_TIMEOUT;
        return false;
    }
    const int result = std::fseek(source->file, offset,
                                  origin == DRMP3_SEEK_SET ? SEEK_SET : SEEK_CUR);
    board::sd_unlock();
    if (result != 0) source->error = ESP_FAIL;
    return result == 0;
}

drmp3_bool32 locked_mp3_tell(void* user, drmp3_int64* cursor) {
    auto* source = static_cast<LockedAudioFile*>(user);
    if (source == nullptr || source->file == nullptr || cursor == nullptr) return false;
    if (board::sd_lock(2000) != ESP_OK) {
        source->error = ESP_ERR_TIMEOUT;
        return false;
    }
    const long position = std::ftell(source->file);
    board::sd_unlock();
    if (position < 0) {
        source->error = ESP_FAIL;
        return false;
    }
    *cursor = position;
    return true;
}

void close_audio_file(FILE* file) {
    if (file == nullptr) return;
    if (board::sd_lock(30000) != ESP_OK) {
        ESP_LOGE(kTag, "Could not safely close an SD audio file");
        return;
    }
    std::fclose(file);
    board::sd_unlock();
}

class PlaybackReservation final {
public:
    PlaybackReservation() {
        bool expected = false;
        acquired_ = s_file_playback.compare_exchange_strong(expected, true);
    }
    ~PlaybackReservation() { if (acquired_) s_file_playback = false; }
    bool acquired() const { return acquired_; }
private:
    bool acquired_{};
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
    esp_codec_dev_sample_info_t playback_info = default_audio_info();
    if (esp_codec_dev_open(s_playback, &playback_info) != ESP_CODEC_DEV_OK) return ESP_FAIL;
    s_available = true;
    if (apply_settings() != ESP_OK) {
        s_available = false;
        (void)esp_codec_dev_close(s_playback);
        return ESP_FAIL;
    }
    // A 100 ms stereo tone is 6.4 KiB, larger than this task's entire stack.
    // Keep it in DMA-capable heap storage for the lifetime of the audio service.
    s_alarm_tone = static_cast<int16_t*>(heap_caps_calloc(
        kAlarmFrames * 2, sizeof(*s_alarm_tone), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (s_alarm_tone == nullptr) {
        s_available = false;
        (void)esp_codec_dev_close(s_playback);
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(alarm_task, "dormhub_audio", 4096, nullptr, 5, nullptr) != pdPASS) {
        heap_caps_free(s_alarm_tone);
        s_alarm_tone = nullptr;
        s_available = false;
        (void)esp_codec_dev_close(s_playback);
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(kTag, "ES8311 speaker and ES7210 dual microphone ready");
    return ESP_OK;
}

bool available() { return s_available; }

esp_err_t apply_settings() {
    if (!s_available || s_playback == nullptr) return ESP_ERR_INVALID_STATE;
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
    if (!s_available || s_microphone || s_alarm || relative_path == nullptr ||
        std::strstr(relative_path, "..") != nullptr)
        return ESP_ERR_INVALID_ARG;
    PlaybackReservation reservation;
    if (!reservation.acquired()) return ESP_ERR_INVALID_STATE;
    char path[224]{};
    std::snprintf(path, sizeof(path), "/sdcard/assets/audio/%s", relative_path);
    if (board::sd_lock(2000) != ESP_OK) return ESP_ERR_TIMEOUT;
    FILE* file = std::fopen(path, "rb");
    if (file == nullptr) { board::sd_unlock(); return ESP_ERR_NOT_FOUND; }
    WavHeader header{};
    bool valid = std::fread(&header, 1, sizeof(header), file) == sizeof(header) &&
                 std::memcmp(header.riff, "RIFF", 4) == 0 &&
                 std::memcmp(header.wave, "WAVE", 4) == 0 && header.format == 1 &&
                 header.bits == 16 && (header.channels == 1 || header.channels == 2) &&
                 supported_sample_rate(header.sample_rate);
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
    board::sd_unlock();
    esp_codec_dev_sample_info_t info{
        .bits_per_sample = 16, .channel = static_cast<uint8_t>(header.channels),
        .channel_mask = 0, .sample_rate = header.sample_rate, .mclk_multiple = 0,
    };
    if (!lock_playback()) { close_audio_file(file); return ESP_ERR_TIMEOUT; }
    if (esp_codec_dev_close(s_playback) != ESP_CODEC_DEV_OK) {
        (void)restore_default_playback_locked();
        unlock_playback();
        close_audio_file(file); return ESP_FAIL;
    }
    if (esp_codec_dev_open(s_playback, &info) != ESP_CODEC_DEV_OK) {
        (void)restore_default_playback_locked();
        unlock_playback();
        close_audio_file(file); return ESP_FAIL;
    }
    unlock_playback();
    s_stop_playback = false;
    esp_err_t playback_result = ESP_OK;
    uint8_t buffer[2048];
    while (!s_alarm && !s_stop_playback) {
        if (board::sd_lock(2000) != ESP_OK) {
            playback_result = ESP_ERR_TIMEOUT;
            break;
        }
        const size_t read = std::fread(buffer, 1, sizeof(buffer), file);
        const bool read_failed = read == 0 && std::ferror(file) != 0;
        board::sd_unlock();
        if (read == 0) {
            if (read_failed) playback_result = ESP_FAIL;
            break;
        }
        if (!lock_playback()) { playback_result = ESP_ERR_TIMEOUT; break; }
        const bool ok = esp_codec_dev_write(s_playback, buffer, read) == ESP_CODEC_DEV_OK;
        unlock_playback();
        if (!ok) { playback_result = ESP_FAIL; break; }
    }
    close_audio_file(file);
    if (!lock_playback()) return ESP_ERR_TIMEOUT;
    if (esp_codec_dev_close(s_playback) != ESP_CODEC_DEV_OK) playback_result = ESP_FAIL;
    const esp_err_t result = restore_default_playback_locked() ? ESP_OK : ESP_FAIL;
    unlock_playback();
    return playback_result != ESP_OK ? playback_result : result;
}

esp_err_t play_mp3(const char* relative_path) {
    if (!s_available || s_microphone || s_alarm || relative_path == nullptr ||
        std::strstr(relative_path, "..") != nullptr)
        return ESP_ERR_INVALID_ARG;
    PlaybackReservation reservation;
    if (!reservation.acquired()) return ESP_ERR_INVALID_STATE;
    char path[224]{};
    std::snprintf(path, sizeof(path), "/sdcard/assets/audio/%s", relative_path);
    if (board::sd_lock(2000) != ESP_OK) return ESP_ERR_TIMEOUT;
    LockedAudioFile source{std::fopen(path, "rb")};
    board::sd_unlock();
    if (source.file == nullptr) return ESP_ERR_NOT_FOUND;
    auto allocate_audio_heap = [](size_t bytes) {
        void* memory = heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (memory == nullptr) memory = heap_caps_calloc(1, bytes, MALLOC_CAP_8BIT);
        return memory;
    };
    std::unique_ptr<drmp3, decltype(&heap_caps_free)> decoder(
        static_cast<drmp3*>(allocate_audio_heap(sizeof(drmp3))), &heap_caps_free);
    std::unique_ptr<int16_t, decltype(&heap_caps_free)> pcm(
        static_cast<int16_t*>(allocate_audio_heap(1152 * 2 * sizeof(int16_t))), &heap_caps_free);
    if (!decoder || !pcm) {
        close_audio_file(source.file);
        return ESP_ERR_NO_MEM;
    }
    if (!drmp3_init(decoder.get(), locked_mp3_read, locked_mp3_seek, locked_mp3_tell,
                    nullptr, &source, nullptr)) {
        const esp_err_t result = source.error == ESP_OK ? ESP_ERR_NOT_SUPPORTED : source.error;
        close_audio_file(source.file);
        return result;
    }
    if (decoder->channels == 0 || decoder->channels > 2 ||
        !supported_sample_rate(decoder->sampleRate)) {
        drmp3_uninit(decoder.get());
        close_audio_file(source.file);
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_codec_dev_sample_info_t info{
        .bits_per_sample = 16, .channel = static_cast<uint8_t>(decoder->channels),
        .channel_mask = 0, .sample_rate = decoder->sampleRate, .mclk_multiple = 0,
    };
    if (!lock_playback()) {
        drmp3_uninit(decoder.get());
        close_audio_file(source.file);
        return ESP_ERR_TIMEOUT;
    }
    if (esp_codec_dev_close(s_playback) != ESP_CODEC_DEV_OK) {
        (void)restore_default_playback_locked();
        unlock_playback();
        drmp3_uninit(decoder.get());
        close_audio_file(source.file);
        return ESP_FAIL;
    }
    if (esp_codec_dev_open(s_playback, &info) != ESP_CODEC_DEV_OK) {
        (void)restore_default_playback_locked();
        unlock_playback();
        drmp3_uninit(decoder.get());
        close_audio_file(source.file);
        return ESP_FAIL;
    }
    unlock_playback();
    s_stop_playback = false;
    esp_err_t playback_result = ESP_OK;
    while (!s_alarm && !s_stop_playback) {
        const drmp3_uint64 frames = drmp3_read_pcm_frames_s16(decoder.get(), 1152, pcm.get());
        if (frames == 0) {
            if (source.error != ESP_OK) playback_result = source.error;
            break;
        }
        if (!lock_playback()) { playback_result = ESP_ERR_TIMEOUT; break; }
        const bool ok = esp_codec_dev_write(s_playback, pcm.get(),
                static_cast<int>(frames * decoder->channels * sizeof(int16_t))) == ESP_CODEC_DEV_OK;
        unlock_playback();
        if (!ok) { playback_result = ESP_FAIL; break; }
    }
    drmp3_uninit(decoder.get());
    close_audio_file(source.file);
    if (!lock_playback()) return ESP_ERR_TIMEOUT;
    if (esp_codec_dev_close(s_playback) != ESP_CODEC_DEV_OK) playback_result = ESP_FAIL;
    const esp_err_t result = restore_default_playback_locked() ? ESP_OK : ESP_FAIL;
    unlock_playback();
    return playback_result != ESP_OK ? playback_result : result;
}

void stop_playback() { s_stop_playback = true; }
bool playback_active() { return s_file_playback; }

esp_err_t begin_capture() {
    if (!s_available || s_microphone || s_file_playback || s_alarm) return ESP_ERR_INVALID_STATE;
    if (!lock_playback()) return ESP_ERR_TIMEOUT;
    esp_codec_dev_sample_info_t info = default_audio_info();
    if (esp_codec_dev_close(s_playback) != ESP_CODEC_DEV_OK) {
        (void)restore_default_playback_locked();
        unlock_playback();
        return ESP_FAIL;
    }
    if (esp_codec_dev_open(s_record, &info) != ESP_CODEC_DEV_OK) {
        (void)esp_codec_dev_close(s_record);
        (void)restore_default_playback_locked();
        unlock_playback();
        return ESP_FAIL;
    }
    s_microphone = true;
    unlock_playback();
    return ESP_OK;
}

esp_err_t read_capture(void* samples, size_t bytes) {
    if (!s_microphone || samples == nullptr || bytes == 0) return ESP_ERR_INVALID_STATE;
    return esp_codec_dev_read(s_record, samples, bytes) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

void end_capture() {
    if (!s_microphone || !lock_playback()) return;
    s_microphone = false;
    esp_codec_dev_sample_info_t info = default_audio_info();
    (void)esp_codec_dev_close(s_record);
    const bool restored = esp_codec_dev_open(s_playback, &info) == ESP_CODEC_DEV_OK;
    unlock_playback();
    if (restored) (void)apply_settings();
    else s_available = false;
}
bool microphone_active() { return s_microphone; }

}  // namespace dormhub::audio
