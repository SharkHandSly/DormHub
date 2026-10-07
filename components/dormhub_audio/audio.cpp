#include "dormhub/audio.hpp"
#include "dormhub/audio_transport.hpp"
#include "dormhub/mp3_eof.hpp"
#include "dormhub/pcm_ring.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

#include "codec_board.h"
#include "codec_init.h"
#include "dormhub/board.hpp"
#include "dormhub/model.hpp"
#include "esp_codec_dev.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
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
std::atomic_bool s_available{false};
SemaphoreHandle_t s_playback_mutex;
int16_t* s_alarm_tone;
constexpr size_t kAlarmFrames = 1600;
TaskHandle_t s_output_task;
StaticSemaphore_t s_pcm_mutex_storage;
SemaphoreHandle_t s_pcm_mutex;
std::atomic<uint32_t> s_pcm_revision{0};

// The payload and bookkeeping live together in PSRAM. Only short copies and
// metadata operations hold the queue mutex; the SD producer never owns the
// codec mutex while reading or decoding.
struct PcmSession {
    PcmRing ring;
    uint32_t ticket{}, epoch{}, serial{}, rate{};
    uint64_t prefill_frames{};
    bool active{}, ready{}, eof{};
    esp_err_t error{ESP_OK};
    int64_t last_write_finished{};
};
PcmSession* s_pcm;

void notify_output() { if (s_output_task != nullptr) xTaskNotifyGive(s_output_task); }
void lock_pcm() { xSemaphoreTake(s_pcm_mutex, portMAX_DELAY); }
void unlock_pcm() { xSemaphoreGive(s_pcm_mutex); }

// Transport state for file playback. The ordering rules live in
// audio_transport.hpp so the host tests can pin them; this file only guards
// them for concurrent access. The old design used a single "stop requested"
// bool that every new play() cleared after opening its file, so a stop arriving
// while that open was in flight was discarded and the item played anyway.
SemaphoreHandle_t s_transport_mutex;
Transport s_transport;
std::atomic<uint32_t> s_elapsed_seconds{0};
std::atomic<uint32_t> s_total_seconds{0};
// Guards s_current_name against the player task and the web handlers that
// read it for the status endpoint.
char s_current_name[kPlaybackNameCapacity]{};
std::atomic<uint32_t> s_stream_rate{0}, s_stream_writes{0}, s_stream_overflows{0};
std::atomic<uint32_t> s_max_decode_us{0}, s_max_sd_read_us{0}, s_max_feed_gap_us{0};
std::atomic_bool s_measure_reads{false};

void record_max(std::atomic<uint32_t>& metric, int64_t duration) {
    const auto value = static_cast<uint32_t>(std::max<int64_t>(0, duration));
    if (value > metric.load()) metric.store(value);
}

// There is one file writer. Exclude intentionally empty DMA during startup,
// pause and seek; the counter then detects missed refills during normal play.
struct StreamTiming {
    int64_t last_write_finished{};
    uint32_t previous_overflows{};
    void suspend() { last_write_finished = 0; }
    void before_write() {
        if (last_write_finished != 0)
            record_max(s_max_feed_gap_us, esp_timer_get_time() - last_write_finished);
    }
    void after_write() {
        const uint32_t current = get_playback_refill_overflows();
        if (last_write_finished != 0)
            s_stream_overflows.fetch_add(current - previous_overflows);
        previous_overflows = current;
        last_write_finished = esp_timer_get_time();
        ++s_stream_writes;
    }
};

void reset_stream_diagnostics(uint32_t rate) {
    s_stream_rate = rate;
    s_stream_writes = 0;
    s_stream_overflows = 0;
    s_max_decode_us = 0;
    s_max_sd_read_us = 0;
    s_max_feed_gap_us = 0;
    s_measure_reads = false;
}

void log_stream_summary() {
    s_measure_reads = false;
    ESP_LOGI(kTag, "Stream rate=%lu writes=%lu refill_overflows=%lu max_decode=%lu max_sd=%lu max_feed_gap=%lu us",
             static_cast<unsigned long>(s_stream_rate.load()),
             static_cast<unsigned long>(s_stream_writes.load()),
             static_cast<unsigned long>(s_stream_overflows.load()),
             static_cast<unsigned long>(s_max_decode_us.load()),
             static_cast<unsigned long>(s_max_sd_read_us.load()),
             static_cast<unsigned long>(s_max_feed_gap_us.load()));
}

bool transport_lock(TickType_t timeout = pdMS_TO_TICKS(1000)) {
    return s_transport_mutex != nullptr &&
           xSemaphoreTake(s_transport_mutex, timeout) == pdTRUE;
}

void transport_unlock() { xSemaphoreGive(s_transport_mutex); }

uint32_t publish_begin() {
    if (!transport_lock()) return 0;
    const uint32_t ticket = s_transport.begin();
    ++s_pcm_revision;
    transport_unlock();
    notify_output();
    return ticket;
}

bool publish_cancelled(uint32_t ticket) {
    if (!transport_lock()) return true;
    const bool cancelled = s_transport.cancelled(ticket);
    transport_unlock();
    return cancelled;
}

uint32_t take_seek_target(uint32_t& revision) {
    if (!transport_lock()) return Transport::kNoSeek;
    const uint32_t target = s_transport.take_seek();
    revision = s_pcm_revision.load();
    transport_unlock();
    return target;
}

bool transport_paused() {
    if (!transport_lock()) return false;
    const bool paused = s_transport.paused();
    transport_unlock();
    return paused;
}

void publish_transport_state(PlaybackState state, const char* name,
                             uint32_t total_seconds) {
    if (transport_lock()) {
        s_transport.set_position(0, total_seconds);
        if (state == PlaybackState::kIdle || name == nullptr) {
            s_current_name[0] = '\0';
        } else {
            std::snprintf(s_current_name, sizeof(s_current_name), "%s", name);
        }
        transport_unlock();
    }
    if (state != PlaybackState::kIdle) {
        s_total_seconds = total_seconds;
        s_elapsed_seconds = 0;
    }
    (void)state;
}

PlaybackState read_transport_state() {
    if (!s_file_playback.load()) return PlaybackState::kIdle;
    bool paused = false;
    if (transport_lock()) {
        paused = s_transport.paused();
        transport_unlock();
    }
    return paused ? PlaybackState::kPaused : PlaybackState::kPlaying;
}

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

// Every reset is serialized with the consumer's front-slot lease. A seek
// invalidates the old epoch immediately, even while its decoder is busy.
void discard_pcm(bool stop, uint32_t revision) {
    if (s_pcm == nullptr || !lock_playback()) return;
    lock_pcm();
    // A newer command may overtake a caller waiting for the codec mutex. Do
    // not let that older flush erase samples already queued for the new seek.
    if (revision == s_pcm_revision.load() && (stop || s_pcm->epoch != revision)) {
        s_pcm->ring.reset(revision);
        s_pcm->ready = false;
        s_pcm->eof = false;
        if (stop) s_pcm->active = false;
    }
    unlock_pcm();
    unlock_playback();
    notify_output();
}

bool begin_pcm(uint32_t ticket, uint32_t rate, uint64_t prefill_frames,
               uint32_t& epoch) {
    if (!lock_playback()) return false;
    epoch = s_pcm_revision.load();
    lock_pcm();
    s_pcm->ring.reset(epoch);
    s_pcm->ticket = ticket;
    s_pcm->epoch = epoch;
    ++s_pcm->serial;
    s_pcm->rate = rate;
    s_pcm->prefill_frames = prefill_frames;
    s_pcm->active = true;
    s_pcm->ready = s_pcm->eof = false;
    s_pcm->error = ESP_OK;
    s_pcm->last_write_finished = 0;
    unlock_pcm();
    reset_stream_diagnostics(rate);
    unlock_playback();
    notify_output();
    return true;
}

bool reset_pcm_after_seek(uint32_t epoch, uint32_t elapsed) {
    if (!lock_playback()) return false;
    lock_pcm();
    if (epoch == s_pcm_revision.load()) {
        s_pcm->ring.reset(epoch);
        s_pcm->epoch = epoch;
        s_pcm->ready = s_pcm->eof = false;
        s_pcm->last_write_finished = 0;
        s_elapsed_seconds = elapsed;
    }
    unlock_pcm();
    unlock_playback();
    notify_output();
    return true;
}

enum class PcmResult { kDone, kSeek, kCancelled, kFailed };

PcmResult queue_pcm(const void* data, size_t bytes, uint32_t frames,
                    uint64_t end_frame, uint32_t ticket, uint32_t epoch,
                    esp_err_t& error) {
    while (true) {
        if (s_alarm || s_microphone || publish_cancelled(ticket)) return PcmResult::kCancelled;
        if (epoch != s_pcm_revision.load()) return PcmResult::kSeek;
        lock_pcm();
        error = s_pcm->error;
        const bool active = s_pcm->active;
        const bool pushed = error == ESP_OK && active &&
            s_pcm->ring.push(data, bytes, frames, end_frame, epoch);
        unlock_pcm();
        if (error != ESP_OK || !active) {
            if (error == ESP_OK) error = ESP_ERR_INVALID_STATE;
            return PcmResult::kFailed;
        }
        if (pushed) { notify_output(); return PcmResult::kDone; }
        // A full queue is normal. Poll controls without keeping either mutex;
        // paused audio retains its samples, but stop/seek remain responsive.
        vTaskDelay(1);
    }
}

PcmResult drain_pcm(uint32_t ticket, uint32_t epoch, esp_err_t& error) {
    lock_pcm();
    if (epoch == s_pcm->epoch) s_pcm->eof = true;
    unlock_pcm();
    notify_output();
    while (true) {
        if (s_alarm || s_microphone || publish_cancelled(ticket)) return PcmResult::kCancelled;
        if (epoch != s_pcm_revision.load()) return PcmResult::kSeek;
        lock_pcm();
        error = s_pcm->error;
        const bool empty = s_pcm->ring.count() == 0;
        const uint32_t rate = s_pcm->rate;
        const int64_t last_write = s_pcm->last_write_finished;
        unlock_pcm();
        if (error != ESP_OK) return PcmResult::kFailed;
        // esp_codec_dev_write returns when I2S accepts the samples. The final
        // six 240-frame DMA descriptors still need time to leave the device.
        // Keep observing transport during this tail instead of closing early.
        const int64_t dma_tail_us = rate == 0 ? 0 : (1440LL * 1000000 + rate - 1) / rate;
        if (empty && !transport_paused() &&
            (last_write == 0 || esp_timer_get_time() - last_write >= dma_tail_us))
            return PcmResult::kDone;
        vTaskDelay(1);
    }
}

void end_pcm() {
    // No codec close can race a leased slot, including error/stop cleanup.
    while (!lock_playback(pdMS_TO_TICKS(250))) vTaskDelay(1);
    lock_pcm();
    s_pcm->active = false;
    s_pcm->ring.reset(s_pcm_revision.load());
    unlock_pcm();
    unlock_playback();
    notify_output();
    log_stream_summary();
}

bool consume_pcm(StreamTiming& timing, uint32_t& serial, uint32_t& epoch) {
    if (!s_file_playback || s_alarm || s_microphone || transport_paused()) {
        timing.suspend();
        return false;
    }
    if (!lock_playback(pdMS_TO_TICKS(50))) return false;
    lock_pcm();
    if (serial != s_pcm->serial || epoch != s_pcm->epoch) {
        serial = s_pcm->serial;
        epoch = s_pcm->epoch;
        timing.suspend();
    }
    if (s_pcm->active && !s_pcm->ready &&
        (s_pcm->eof || s_pcm->ring.queued_frames() >= s_pcm->prefill_frames))
        s_pcm->ready = true;
    const bool waiting_prefill = !s_pcm->ready;
    const PcmRing::Slot* slot = s_pcm->active && s_pcm->ready &&
        epoch == s_pcm_revision.load() && s_pcm->error == ESP_OK ? s_pcm->ring.front() : nullptr;
    const uint32_t ticket = s_pcm->ticket;
    const uint32_t rate = s_pcm->rate;
    unlock_pcm();
    // Control can change while waiting for the codec mutex. Recheck it before
    // a write; commands release the transport mutex before acquiring playback.
    if (slot == nullptr || s_alarm || s_microphone || transport_paused() ||
        publish_cancelled(ticket) || epoch != s_pcm_revision.load()) {
        if (waiting_prefill || epoch != s_pcm_revision.load()) timing.suspend();
        unlock_playback();
        return false;
    }
    timing.before_write();
    const bool ok = esp_codec_dev_write(s_playback, const_cast<uint8_t*>(slot->data),
                                        static_cast<int>(slot->bytes)) == ESP_CODEC_DEV_OK;
    timing.after_write();
    lock_pcm();
    if (ok) {
        s_pcm->last_write_finished = timing.last_write_finished;
        if (epoch == s_pcm_revision.load() && rate != 0)
            s_elapsed_seconds = static_cast<uint32_t>(slot->end_frame / rate);
        s_pcm->ring.pop();
    } else {
        s_pcm->error = ESP_FAIL;
    }
    unlock_pcm();
    unlock_playback();
    return ok;
}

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
    StreamTiming timing;
    uint32_t serial = 0, epoch = 0;
    while (true) {
        if (was_active && (!s_alarm || s_file_playback || s_microphone)) {
            (void)apply_settings();
            was_active = false;
        }
        if (consume_pcm(timing, serial, epoch)) continue;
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
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));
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
    uint32_t ticket;
};

size_t locked_mp3_read(void* user, void* output, size_t bytes) {
    auto* source = static_cast<LockedAudioFile*>(user);
    if (source == nullptr || source->file == nullptr) return 0;
    if (publish_cancelled(source->ticket)) {
        source->error = ESP_ERR_INVALID_STATE;
        return 0;
    }
    const int64_t began = esp_timer_get_time();
    if (board::sd_lock(2000) != ESP_OK) {
        source->error = ESP_ERR_TIMEOUT;
        return 0;
    }
    const size_t read = std::fread(output, 1, bytes, source->file);
    if (read < bytes && std::ferror(source->file) != 0) source->error = ESP_FAIL;
    board::sd_unlock();
    if (s_measure_reads) record_max(s_max_sd_read_us, esp_timer_get_time() - began);
    return read;
}

drmp3_bool32 locked_mp3_seek(void* user, int offset, drmp3_seek_origin origin) {
    auto* source = static_cast<LockedAudioFile*>(user);
    if (source == nullptr || source->file == nullptr) return false;
    if (board::sd_lock(2000) != ESP_OK) {
        source->error = ESP_ERR_TIMEOUT;
        return false;
    }
    const int whence = origin == DRMP3_SEEK_SET ? SEEK_SET
                       : origin == DRMP3_SEEK_END ? SEEK_END : SEEK_CUR;
    const int result = std::fseek(source->file, offset, whence);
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

bool seek_mp3_audible(drmp3* decoder, uint64_t frame) {
    if (frame == 0) return drmp3_seek_to_pcm_frame(decoder, 0);
    const uint64_t raw_frame = frame + decoder->delayInPCMFrames;
    // Forward seek uses the raw current position. After resetting to raw zero,
    // read/discard itself skips the encoder delay, so pass audible frames.
    if (raw_frame < decoder->currentPCMFrame ||
        decoder->currentPCMFrame < decoder->delayInPCMFrames) {
        return drmp3_seek_to_pcm_frame(decoder, 0) &&
               drmp3_seek_to_pcm_frame(decoder, frame);
    }
    return drmp3_seek_to_pcm_frame(decoder, raw_frame);
}

class PlaybackReservation final {
public:
    // The generation is captured before the claim, so a stop that lands while
    // the caller is still opening its file is seen as "cancelled" rather than
    // being lost; the caller then unwinds instead of playing.
    explicit PlaybackReservation(uint32_t ticket) : ticket_(ticket) {
        bool expected = false;
        acquired_ = s_file_playback.compare_exchange_strong(expected, true);
        cancelled_ = !acquired_ || publish_cancelled(ticket_);
    }
    ~PlaybackReservation() {
        if (acquired_) { s_file_playback = false; notify_output(); }
    }
    bool acquired() const { return acquired_; }
    bool cancelled() const { return cancelled_ || publish_cancelled(ticket_); }
    uint32_t ticket() const { return ticket_; }
private:
    bool acquired_{};
    bool cancelled_{};
    uint32_t ticket_;
};

}  // namespace

esp_err_t initialize() {
    s_playback_mutex = xSemaphoreCreateMutex();
    if (s_playback_mutex == nullptr) return ESP_ERR_NO_MEM;
    s_transport_mutex = xSemaphoreCreateMutex();
    if (s_transport_mutex == nullptr) return ESP_ERR_NO_MEM;
    s_pcm_mutex = xSemaphoreCreateMutexStatic(&s_pcm_mutex_storage);
    if (s_pcm_mutex == nullptr) return ESP_ERR_NO_MEM;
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
    void* pcm_memory = heap_caps_malloc(sizeof(PcmSession), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (pcm_memory == nullptr) {
        s_available = false;
        (void)esp_codec_dev_close(s_playback);
        return ESP_ERR_NO_MEM;
    }
    s_pcm = new (pcm_memory) PcmSession;
    // A 100 ms stereo tone is 6.4 KiB, larger than this task's entire stack.
    // Codec writes copy it into I2S; PSRAM avoids reserving scarce internal RAM.
    s_alarm_tone = static_cast<int16_t*>(heap_caps_calloc(
        kAlarmFrames * 2, sizeof(*s_alarm_tone), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (s_alarm_tone == nullptr) s_alarm_tone = static_cast<int16_t*>(heap_caps_calloc(
        kAlarmFrames * 2, sizeof(*s_alarm_tone), MALLOC_CAP_8BIT));
    if (s_alarm_tone == nullptr) {
        s_pcm->~PcmSession(); heap_caps_free(s_pcm); s_pcm = nullptr;
        s_available = false;
        (void)esp_codec_dev_close(s_playback);
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreatePinnedToCore(alarm_task, "dormhub_audio", 4096, nullptr, 7,
                              &s_output_task, 1) != pdPASS) {
        heap_caps_free(s_alarm_tone);
        s_alarm_tone = nullptr;
        s_pcm->~PcmSession(); heap_caps_free(s_pcm); s_pcm = nullptr;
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

void set_alarm(bool active) {
    s_alarm = active;
    if (active) discard_pcm(true, s_pcm_revision.load());
    notify_output();
}
bool alarm_active() { return s_alarm; }

PlaybackStatus playback_status() {
    PlaybackStatus status{};
    status.state = read_transport_state();
    status.elapsed_seconds = s_elapsed_seconds.load();
    status.total_seconds = s_total_seconds.load();
    status.volume_percent = static_cast<uint8_t>(configured_volume());
    if (transport_lock()) {
        std::snprintf(status.name, sizeof(status.name), "%s", s_current_name);
        transport_unlock();
    }
    return status;
}

StreamDiagnostics stream_diagnostics() {
    return {s_stream_rate.load(), s_stream_writes.load(), s_stream_overflows.load(),
            s_max_decode_us.load(), s_max_sd_read_us.load(), s_max_feed_gap_us.load()};
}

esp_err_t play_wav(const char* relative_path) {
    return play_wav(relative_path, request_playback());
}

uint32_t request_playback() { return publish_begin(); }
bool playback_request_cancelled(uint32_t ticket) { return publish_cancelled(ticket); }

esp_err_t play_wav(const char* relative_path, uint32_t ticket) {
    if (!s_available || s_microphone || s_alarm || relative_path == nullptr ||
        std::strlen(relative_path) >= kPlaybackNameCapacity ||
        std::strstr(relative_path, "..") != nullptr)
        return ESP_ERR_INVALID_ARG;
    PlaybackReservation reservation(ticket);
    if (!reservation.acquired()) return ESP_ERR_INVALID_STATE;
    if (reservation.cancelled()) return ESP_ERR_INVALID_STATE;
    char path[sizeof("/sdcard/assets/audio/") + kPlaybackNameCapacity]{};
    std::snprintf(path, sizeof(path), "/sdcard/assets/audio/%s", relative_path);
    if (board::sd_lock(2000) != ESP_OK) return ESP_ERR_TIMEOUT;
    FILE* file = std::fopen(path, "rb");
    if (file == nullptr) { board::sd_unlock(); return ESP_ERR_NOT_FOUND; }
    WavHeader header{};
    bool valid = std::fread(&header, 1, sizeof(header), file) == sizeof(header) &&
                 std::memcmp(header.riff, "RIFF", 4) == 0 &&
                 std::memcmp(header.wave, "WAVE", 4) == 0 &&
                 std::memcmp(header.fmt, "fmt ", 4) == 0 && header.fmt_size >= 16 &&
                 header.format == 1 &&
                 header.bits == 16 && (header.channels == 1 || header.channels == 2) &&
                 supported_sample_rate(header.sample_rate) &&
                 header.block_align == header.channels * 2U &&
                 header.byte_rate == header.sample_rate * header.channels * 2U;
    if (!valid) { std::fclose(file); board::sd_unlock(); return ESP_ERR_NOT_SUPPORTED; }
    if (header.fmt_size > 16 &&
        std::fseek(file, header.fmt_size - 16 + (header.fmt_size & 1U), SEEK_CUR) != 0) {
        std::fclose(file); board::sd_unlock(); return ESP_FAIL;
    }
    bool data_found = false;
    uint32_t data_bytes = 0;
    while (!data_found) {
        if (reservation.cancelled()) {
            std::fclose(file); board::sd_unlock(); return ESP_ERR_INVALID_STATE;
        }
        char id[4]{};
        uint32_t chunk_size = 0;
        if (std::fread(id, 1, sizeof(id), file) != sizeof(id) ||
            std::fread(&chunk_size, 1, sizeof(chunk_size), file) != sizeof(chunk_size)) break;
        if (std::memcmp(id, "data", 4) == 0) { data_found = true; data_bytes = chunk_size; }
        else if (std::fseek(file, chunk_size + (chunk_size & 1U), SEEK_CUR) != 0) break;
    }
    if (!data_found || data_bytes == 0 || data_bytes % header.block_align != 0) {
        std::fclose(file); board::sd_unlock(); return ESP_ERR_INVALID_RESPONSE;
    }
    const long data_offset = std::ftell(file);
    board::sd_unlock();
    if (data_offset < 0) { close_audio_file(file); return ESP_FAIL; }
    const uint32_t bytes_per_second =
        header.byte_rate != 0 ? header.byte_rate
                              : header.sample_rate * header.channels * 2U;
    // Duration and seek bounds come from the data chunk, not header.size: the
    // RIFF size also covers the header, which would overstate the track length.
    if (bytes_per_second != 0 && header.size > 8 && data_bytes > header.size - 8) {
        data_bytes = header.size - 8;
    }
    const uint32_t wav_total_seconds =
        bytes_per_second == 0 ? 0 : data_bytes / bytes_per_second;
    // The loop reads straight from the end of the header scan, so remembering
    // that offset lets a seek jump anywhere in the data chunk with fseek.
    const uint32_t wav_data_bytes = data_bytes;
    if (reservation.cancelled()) { close_audio_file(file); return ESP_ERR_INVALID_STATE; }
    publish_transport_state(PlaybackState::kPlaying, relative_path, wav_total_seconds);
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
    esp_err_t playback_result = ESP_OK;
    uint8_t buffer[2048];
    uint32_t played_bytes = 0;
    uint32_t epoch = 0;
    if (!begin_pcm(ticket, header.sample_rate, (header.sample_rate * 120U + 999U) / 1000U, epoch))
        playback_result = ESP_ERR_TIMEOUT;
    while (playback_result == ESP_OK && !s_alarm && !reservation.cancelled()) {
        uint32_t seek_revision = epoch;
        const uint32_t seek_target = take_seek_target(seek_revision);
        if (seek_target != Transport::kNoSeek && bytes_per_second != 0) {
            s_measure_reads = false;
            const uint32_t clamped = clamp_seek_seconds(seek_target, wav_total_seconds);
            uint64_t byte_target = static_cast<uint64_t>(clamped) * bytes_per_second;
            byte_target -= byte_target % (header.channels * 2U);
            if (wav_data_bytes != 0) byte_target = std::min<uint64_t>(byte_target, wav_data_bytes);
            if (board::sd_lock(2000) == ESP_OK) {
                const int moved = std::fseek(file, data_offset + static_cast<long>(byte_target), SEEK_SET);
                board::sd_unlock();
                if (moved != 0) { playback_result = ESP_FAIL; break; }
                played_bytes = static_cast<uint32_t>(byte_target);
                epoch = seek_revision;
                if (!reset_pcm_after_seek(epoch, static_cast<uint32_t>(byte_target / bytes_per_second))) {
                    playback_result = ESP_ERR_TIMEOUT; break;
                }
            } else { playback_result = ESP_ERR_TIMEOUT; break; }
        }
        if (epoch != s_pcm_revision.load()) continue;
        // A seek also moves a paused track. Resume feeds samples from the new
        // cursor rather than applying a deferred jump after playback starts.
        if (transport_paused()) {
            s_measure_reads = false;
            vTaskDelay(1);
            continue;
        }
        const int64_t began = esp_timer_get_time();
        if (board::sd_lock(2000) != ESP_OK) {
            playback_result = ESP_ERR_TIMEOUT;
            break;
        }
        const size_t remaining = wav_data_bytes > played_bytes ? wav_data_bytes - played_bytes : 0;
        const size_t wanted = std::min(sizeof(buffer), remaining);
        const size_t read = wanted == 0 ? 0 : std::fread(buffer, 1, wanted, file);
        const bool read_failed = read == 0 && std::ferror(file) != 0;
        board::sd_unlock();
        record_max(s_max_sd_read_us, esp_timer_get_time() - began);
        if (read == 0) {
            if (read_failed || (wanted != 0 && played_bytes < wav_data_bytes)) playback_result = ESP_FAIL;
            if (playback_result == ESP_OK) {
                const auto drained = drain_pcm(ticket, epoch, playback_result);
                if (drained == PcmResult::kSeek) continue;
                if (drained == PcmResult::kCancelled) playback_result = ESP_ERR_INVALID_STATE;
            }
            break;
        }
        if (read % header.block_align != 0) { playback_result = ESP_FAIL; break; }
        const uint32_t next_bytes = played_bytes + static_cast<uint32_t>(read);
        const auto queued = queue_pcm(buffer, read, read / header.block_align,
            next_bytes / header.block_align, ticket, epoch, playback_result);
        if (queued == PcmResult::kSeek) continue;
        if (queued == PcmResult::kCancelled) { playback_result = ESP_ERR_INVALID_STATE; break; }
        if (queued == PcmResult::kFailed) break;
        played_bytes = next_bytes;
    }
    if (playback_result == ESP_OK && (s_alarm || reservation.cancelled()))
        playback_result = ESP_ERR_INVALID_STATE;
    end_pcm();
    close_audio_file(file);
    publish_transport_state(PlaybackState::kIdle, nullptr, 0);
    if (!lock_playback()) return ESP_ERR_TIMEOUT;
    if (esp_codec_dev_close(s_playback) != ESP_CODEC_DEV_OK) playback_result = ESP_FAIL;
    const esp_err_t result = restore_default_playback_locked() ? ESP_OK : ESP_FAIL;
    unlock_playback();
    return playback_result != ESP_OK ? playback_result : result;
}

esp_err_t play_mp3(const char* relative_path) {
    return play_mp3(relative_path, request_playback());
}

esp_err_t play_mp3(const char* relative_path, uint32_t ticket) {
    if (!s_available || s_microphone || s_alarm || relative_path == nullptr ||
        std::strlen(relative_path) >= kPlaybackNameCapacity ||
        std::strstr(relative_path, "..") != nullptr)
        return ESP_ERR_INVALID_ARG;
    PlaybackReservation reservation(ticket);
    if (!reservation.acquired()) return ESP_ERR_INVALID_STATE;
    if (reservation.cancelled()) return ESP_ERR_INVALID_STATE;
    char path[sizeof("/sdcard/assets/audio/") + kPlaybackNameCapacity]{};
    std::snprintf(path, sizeof(path), "/sdcard/assets/audio/%s", relative_path);
    if (board::sd_lock(2000) != ESP_OK) return ESP_ERR_TIMEOUT;
    LockedAudioFile source{std::fopen(path, "rb"), ESP_OK, ticket};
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
    const drmp3_uint64 total_frames = mp3_output_frame_count(
        drmp3_get_pcm_frame_count(decoder.get()), decoder->totalPCMFrameCount,
        decoder->delayInPCMFrames);
    if (total_frames == 0 || source.error != ESP_OK || reservation.cancelled()) {
        drmp3_uninit(decoder.get());
        close_audio_file(source.file);
        return source.error != ESP_OK ? source.error
               : reservation.cancelled() ? ESP_ERR_INVALID_STATE : ESP_ERR_INVALID_RESPONSE;
    }
    const uint32_t total_seconds =
        (total_frames == 0 || total_frames == DRMP3_UINT64_MAX || decoder->sampleRate == 0)
            ? 0
            : static_cast<uint32_t>(total_frames / decoder->sampleRate);
    publish_transport_state(PlaybackState::kPlaying, relative_path, total_seconds);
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
    esp_err_t playback_result = ESP_OK;
    drmp3_uint64 frames_played = 0;
    uint32_t epoch = 0;
    if (!begin_pcm(ticket, decoder->sampleRate, 12U * 1152U, epoch))
        playback_result = ESP_ERR_TIMEOUT;
    while (playback_result == ESP_OK && !s_alarm && !reservation.cancelled()) {
        uint32_t seek_revision = epoch;
        const uint32_t seek_target = take_seek_target(seek_revision);
        if (seek_target != Transport::kNoSeek && decoder->sampleRate != 0) {
            s_measure_reads = false;
            const uint32_t clamped = clamp_seek_seconds(seek_target, total_seconds);
            const drmp3_uint64 frame_target =
                static_cast<drmp3_uint64>(clamped) * decoder->sampleRate;
            if (!seek_mp3_audible(decoder.get(), frame_target)) {
                playback_result = source.error != ESP_OK ? source.error : ESP_FAIL;
                break;
            }
            frames_played = frame_target;
            epoch = seek_revision;
            if (!reset_pcm_after_seek(epoch, clamped)) { playback_result = ESP_ERR_TIMEOUT; break; }
        }
        if (epoch != s_pcm_revision.load()) continue;
        if (transport_paused()) {
            s_measure_reads = false;
            vTaskDelay(1);
            continue;
        }
        s_measure_reads = true;
        const int64_t began = esp_timer_get_time();
        const drmp3_uint64 frames = drmp3_read_pcm_frames_s16(decoder.get(), 1152, pcm.get());
        record_max(s_max_decode_us, esp_timer_get_time() - began);
        if (epoch != s_pcm_revision.load() && !reservation.cancelled()) continue;
        if (frames == 0) {
            if (source.error != ESP_OK) playback_result = source.error;
            else if (total_frames != DRMP3_UINT64_MAX && frames_played < total_frames) {
                ESP_LOGW(kTag, "MP3 EOF frames=%llu expected=%llu decoder=%llu raw=%llu delay=%lu padding=%lu at_end=%d",
                         static_cast<unsigned long long>(frames_played),
                         static_cast<unsigned long long>(total_frames),
                         static_cast<unsigned long long>(decoder->currentPCMFrame),
                         static_cast<unsigned long long>(decoder->totalPCMFrameCount),
                         static_cast<unsigned long>(decoder->delayInPCMFrames),
                         static_cast<unsigned long>(decoder->paddingInPCMFrames), decoder->atEnd);
            }
            if (playback_result == ESP_OK && !mp3_eof_complete({
                    total_frames, frames_played, decoder->currentPCMFrame,
                    decoder->totalPCMFrameCount, decoder->delayInPCMFrames,
                    decoder->paddingInPCMFrames,
                    decoder->pcmFramesConsumedInMP3Frame + decoder->pcmFramesRemainingInMP3Frame,
                    decoder->atEnd != 0, source.error == ESP_OK}))
                playback_result = ESP_ERR_INVALID_RESPONSE;
            if (playback_result == ESP_OK) {
                const auto drained = drain_pcm(ticket, epoch, playback_result);
                if (drained == PcmResult::kSeek) continue;
                if (drained == PcmResult::kCancelled) playback_result = ESP_ERR_INVALID_STATE;
            }
            break;
        }
        const auto queued = queue_pcm(pcm.get(), frames * decoder->channels * sizeof(int16_t),
            static_cast<uint32_t>(frames), frames_played + frames, ticket, epoch, playback_result);
        if (queued == PcmResult::kSeek) continue;
        if (queued == PcmResult::kCancelled) { playback_result = ESP_ERR_INVALID_STATE; break; }
        if (queued == PcmResult::kFailed) break;
        frames_played += frames;
    }
    if (playback_result == ESP_OK && (s_alarm || reservation.cancelled()))
        playback_result = ESP_ERR_INVALID_STATE;
    end_pcm();
    drmp3_uninit(decoder.get());
    close_audio_file(source.file);
    publish_transport_state(PlaybackState::kIdle, nullptr, 0);
    if (!lock_playback()) return ESP_ERR_TIMEOUT;
    if (esp_codec_dev_close(s_playback) != ESP_CODEC_DEV_OK) playback_result = ESP_FAIL;
    const esp_err_t result = restore_default_playback_locked() ? ESP_OK : ESP_FAIL;
    unlock_playback();
    return playback_result != ESP_OK ? playback_result : result;
}

void stop_playback() {
    if (transport_lock()) {
        s_transport.stop();
        const uint32_t revision = ++s_pcm_revision;
        transport_unlock();
        discard_pcm(true, revision);
    }
}
void pause_playback() {
    if (transport_lock()) {
        s_transport.pause();
        transport_unlock();
        notify_output();
    }
}
void resume_playback() {
    if (transport_lock()) {
        s_transport.resume();
        transport_unlock();
        notify_output();
    }
}
void seek_playback(uint32_t seconds) {
    if (transport_lock()) {
        s_transport.seek(seconds);
        const uint32_t revision = ++s_pcm_revision;
        transport_unlock();
        discard_pcm(false, revision);
    }
}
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
