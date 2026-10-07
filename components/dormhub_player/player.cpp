#include "dormhub/player.hpp"
#include "dormhub/player_policy.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <memory>
#include <strings.h>
#include <sys/stat.h>

#include "dormhub/board.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

namespace dormhub::player {
namespace {
constexpr char kTag[] = "player";
constexpr char kNamespace[] = "player";
SemaphoreHandle_t s_mutex;
storage::AudioEntry* s_library;
static_assert(sizeof(storage::AudioEntry::name) == audio::kPlaybackNameCapacity);
static_assert(kLibraryCapacity < kNoTrack);
uint16_t s_count;
uint16_t s_current = kNoTrack;
Mode s_mode = Mode::kSequence;
esp_err_t s_error = ESP_OK;
bool s_sd_online;
bool s_pending;
bool s_worker_active;
bool s_wants_play;
bool s_paused;
uint32_t s_ticket;
uint32_t s_revision;
char s_selected_name[audio::kPlaybackNameCapacity]{};
audio::PlaybackStatus s_last_position{};

storage::AudioEntry* allocate_library() {
    auto* entries = static_cast<storage::AudioEntry*>(heap_caps_calloc(
        kLibraryCapacity, sizeof(storage::AudioEntry), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (entries == nullptr)
        entries = static_cast<storage::AudioEntry*>(heap_caps_calloc(
            kLibraryCapacity, sizeof(storage::AudioEntry), MALLOC_CAP_8BIT));
    return entries;
}

class Guard final {
public:
    explicit Guard(bool wait = false)
        : locked_(s_mutex && xSemaphoreTake(s_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
        // Worker completion cannot be dropped: that would leave the UI in a
        // playing state without a live decoder. Controls use bounded waits.
        while (wait && s_mutex && !locked_)
            locked_ = xSemaphoreTake(s_mutex, pdMS_TO_TICKS(1000)) == pdTRUE;
    }
    ~Guard() { if (locked_) xSemaphoreGive(s_mutex); }
    bool locked() const { return locked_; }
private:
    bool locked_;
};

void stop_locked() {
    // Invalidate the pending generation while still holding the same mutex
    // used by the worker to claim it. No delayed start can revive this stop.
    ++s_revision;
    s_pending = false;
    s_wants_play = false;
    s_paused = false;
    audio::stop_playback();
}

esp_err_t play_locked(uint16_t index) {
    if (!s_sd_online || !board::sd_mounted()) return s_error = ESP_ERR_NOT_FOUND;
    if (s_count == 0) return s_error = ESP_ERR_NOT_FOUND;
    if (index >= s_count) return s_error = ESP_ERR_INVALID_ARG;
    if (!audio::available() || audio::alarm_active() || audio::microphone_active())
        return s_error = ESP_ERR_INVALID_STATE;
    const uint32_t ticket = audio::request_playback();
    if (ticket == 0) return s_error = ESP_ERR_TIMEOUT;
    ++s_revision;
    s_ticket = ticket;
    s_current = index;
    std::snprintf(s_selected_name, sizeof(s_selected_name), "%s", s_library[index].name);
    s_last_position = {};
    s_pending = true;
    s_wants_play = true;
    s_paused = false;
    s_error = ESP_OK;
    return ESP_OK;
}

void worker(void*) {
    while (true) {
        storage::AudioEntry entry{};
        uint32_t ticket = 0;
        uint32_t revision = 0;
        bool claimed = false;
        {
            Guard guard;
            if (guard.locked() && s_pending && s_current < s_count) {
                entry = s_library[s_current];
                ticket = s_ticket;
                revision = s_revision;
                s_pending = false;
                s_worker_active = true;
                claimed = true;
            }
        }
        if (!claimed) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
        const esp_err_t result = entry.mp3 ? audio::play_mp3(entry.name, ticket)
                                          : audio::play_wav(entry.name, ticket);
        const auto position = audio::playback_status();
        {
            Guard guard(true);
            if (!guard.locked()) continue;
            s_worker_active = false;
            // A skip or stop may arrive anywhere during file open, seeking or
            // decoder shutdown. Its newest requested state always wins.
            if (revision != s_revision) continue;
            s_last_position = position;
            if (!s_wants_play || audio::playback_request_cancelled(ticket)) {
                s_wants_play = false;
                continue;
            }
            if (result != ESP_OK || audio::alarm_active() || audio::microphone_active()) {
                s_wants_play = false;
                s_paused = false;
                s_error = result != ESP_OK ? result : ESP_ERR_INVALID_STATE;
                if (!board::sd_mounted()) s_sd_online = false;
                ESP_LOGW(kTag, "track ended with error: %s (%s)", entry.name,
                         esp_err_to_name(s_error));
                continue;  // Failed tracks never retry or cycle through the list.
            }
            const uint16_t following = next_index(s_mode, s_current, s_count, true, esp_random());
            if (following == kNoTrack) {
                s_wants_play = false;
                s_paused = false;
                s_error = ESP_OK;
            } else {
                if (play_locked(following) != ESP_OK) {
                    // Alarm/SD availability can change between the EOF check
                    // and reserving the following track. A rejected automatic
                    // start must leave no phantom playback intent behind.
                    s_wants_play = false;
                    s_paused = false;
                }
            }
        }
    }
}

Mode load_mode() {
    nvs_handle_t handle = 0;
    if (nvs_open(kNamespace, NVS_READONLY, &handle) != ESP_OK) return Mode::kSequence;
    uint8_t value = 0;
    const esp_err_t result = nvs_get_u8(handle, "mode", &value);
    nvs_close(handle);
    return result == ESP_OK && value <= static_cast<uint8_t>(Mode::kShuffle)
               ? static_cast<Mode>(value) : Mode::kSequence;
}
}  // namespace

esp_err_t initialize() {
    if (s_mutex != nullptr) return ESP_OK;
    s_mutex = xSemaphoreCreateMutex();
    if (s_mutex == nullptr) return ESP_ERR_NO_MEM;
    s_library = allocate_library();
    if (s_library == nullptr) {
        vSemaphoreDelete(s_mutex);
        s_mutex = nullptr;
        return ESP_ERR_NO_MEM;
    }
    s_mode = load_mode();
    if (refresh_library() == ESP_ERR_NO_MEM) {
        heap_caps_free(s_library);
        s_library = nullptr;
        vSemaphoreDelete(s_mutex);
        s_mutex = nullptr;
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreatePinnedToCore(worker, "dormhub_player", 8192, nullptr, 6, nullptr, 1) != pdPASS) {
        heap_caps_free(s_library);
        s_library = nullptr;
        s_count = 0;
        s_current = kNoTrack;
        vSemaphoreDelete(s_mutex);
        s_mutex = nullptr;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(kTag, "firmware player ready, %u tracks, mode=%s", s_count, mode_name(s_mode));
    return ESP_OK;
}

esp_err_t refresh_library() {
    using Library = std::unique_ptr<storage::AudioEntry, decltype(&heap_caps_free)>;
    Library entries(allocate_library(), &heap_caps_free);
    if (!entries) return ESP_ERR_NO_MEM;
    uint16_t count = 0;
    esp_err_t result = ESP_OK;
    bool online = board::sd_mounted();
    if (!online) result = ESP_ERR_NOT_FOUND;
    else if (board::sd_lock(2000) != ESP_OK) result = ESP_ERR_TIMEOUT;
    else {
        errno = 0;
        DIR* directory = opendir("/sdcard/assets/audio");
        const int open_error = errno;
        board::sd_unlock();
        if (directory == nullptr)
            result = open_error == ENOMEM ? ESP_ERR_NO_MEM
                       : open_error == 0 || open_error == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
        else {
            unsigned scanned = 0;
            while (true) {
                // Audio must be able to read between directory entries. Never
                // hold the SD mutex during sorting or copying the 500-entry
                // PSRAM library, and give equal-priority tasks a chance too.
                if (scanned != 0 && scanned % 8U == 0) vTaskDelay(1);
                if (board::sd_lock(2000) != ESP_OK) {
                    result = ESP_ERR_TIMEOUT;
                    break;
                }
                errno = 0;
                dirent* item = readdir(directory);
                if (item == nullptr) {
                    if (errno != 0) result = ESP_FAIL;
                    board::sd_unlock();
                    break;
                }
                storage::AudioEntry candidate{};
                const size_t length = std::strlen(item->d_name);
                ++scanned;
                if (length < 5 || length >= sizeof(entries.get()[0].name) ||
                    std::strstr(item->d_name, "..") != nullptr) {
                    board::sd_unlock();
                    continue;
                }
                const bool mp3 = strcasecmp(item->d_name + length - 4, ".mp3") == 0;
                if (!mp3 && strcasecmp(item->d_name + length - 4, ".wav") != 0) {
                    board::sd_unlock();
                    continue;
                }
                char path[sizeof("/sdcard/assets/audio/") + audio::kPlaybackNameCapacity]{};
                std::snprintf(path, sizeof(path), "/sdcard/assets/audio/%s", item->d_name);
                struct stat info{};
                errno = 0;
                const int stat_result = stat(path, &info);
                const int stat_error = errno;
                const bool regular = stat_result == 0 && S_ISREG(info.st_mode);
                if (regular) {
                    std::memcpy(candidate.name, item->d_name, length + 1);
                    candidate.size = static_cast<uint32_t>(std::max<off_t>(0, info.st_size));
                    candidate.mp3 = mp3;
                }
                board::sd_unlock();
                if (stat_result != 0 && stat_error != 0 && stat_error != ENOENT && stat_error != ENOTDIR) {
                    result = stat_error == ENOMEM ? ESP_ERR_NO_MEM : ESP_FAIL;
                    break;
                }
                if (!regular) continue;
                // Keep the lexically first 500 even if FAT enumerates in a
                // different order after files are copied or removed.
                uint16_t position = 0;
                while (position < count && std::strcmp(entries.get()[position].name, candidate.name) < 0)
                    ++position;
                if (position >= kLibraryCapacity) continue;
                const uint16_t last = count < kLibraryCapacity ? count : kLibraryCapacity - 1;
                for (uint16_t index = last; index > position; --index)
                    entries.get()[index] = entries.get()[index - 1];
                entries.get()[position] = candidate;
                if (count < kLibraryCapacity) ++count;
            }
            // Even a timed-out scan must release its DIR/FatFs resources while
            // holding the SD mutex. Cleanup can wait longer than a read slice.
            while (board::sd_lock(30000) != ESP_OK) vTaskDelay(1);
            if (closedir(directory) != 0 && result == ESP_OK) result = ESP_FAIL;
            board::sd_unlock();
        }
    }
    Guard guard;
    if (!guard.locked()) return ESP_ERR_TIMEOUT;
    // A temporary lock, allocation or read failure does not discard a known
    // library or stop a healthy track. Only a genuine absence clears the list.
    if (result != ESP_OK && result != ESP_ERR_NOT_FOUND) return s_error = result;
    std::memcpy(s_library, entries.get(), kLibraryCapacity * sizeof(*s_library));
    s_count = count;
    s_sd_online = online;
    s_current = kNoTrack;
    for (uint16_t index = 0; index < count; ++index) {
        if (std::strcmp(s_library[index].name, s_selected_name) == 0) { s_current = index; break; }
    }
    if (s_current == kNoTrack) {
        stop_locked();
        s_selected_name[0] = '\0';
        s_last_position = {};
    }
    s_error = result;
    return result;
}

esp_err_t library_entry(uint16_t index, storage::AudioEntry* output) {
    if (output == nullptr) return ESP_ERR_INVALID_ARG;
    Guard guard;
    if (!guard.locked()) return ESP_ERR_TIMEOUT;
    if (index >= s_count) return ESP_ERR_NOT_FOUND;
    *output = s_library[index];
    return ESP_OK;
}

esp_err_t play_index(uint16_t index) {
    Guard guard;
    return guard.locked() ? play_locked(index) : ESP_ERR_TIMEOUT;
}

esp_err_t play(const char* name) {
    if (name == nullptr || name[0] == '\0' || std::strlen(name) >= audio::kPlaybackNameCapacity ||
        std::strchr(name, '/') != nullptr || std::strchr(name, '\\') != nullptr ||
        std::strstr(name, "..") != nullptr) return ESP_ERR_INVALID_ARG;
    Guard guard;
    if (!guard.locked()) return ESP_ERR_TIMEOUT;
    for (uint16_t index = 0; index < s_count; ++index)
        if (std::strcmp(s_library[index].name, name) == 0) return play_locked(index);
    return s_error = ESP_ERR_NOT_FOUND;
}

esp_err_t pause() {
    Guard guard;
    if (!guard.locked()) return ESP_ERR_TIMEOUT;
    if (!s_wants_play) return ESP_ERR_INVALID_STATE;
    s_paused = true;
    audio::pause_playback();
    return ESP_OK;
}

esp_err_t resume() {
    Guard guard;
    if (!guard.locked()) return ESP_ERR_TIMEOUT;
    if (!s_wants_play) return play_locked(s_current == kNoTrack ? 0 : s_current);
    s_paused = false;
    audio::resume_playback();
    return ESP_OK;
}

esp_err_t toggle() {
    Guard guard;
    if (!guard.locked()) return ESP_ERR_TIMEOUT;
    if (!s_wants_play) return play_locked(s_current == kNoTrack ? 0 : s_current);
    s_paused = !s_paused;
    if (s_paused) audio::pause_playback(); else audio::resume_playback();
    return ESP_OK;
}

void stop() {
    Guard guard;
    if (!guard.locked()) return;
    const auto position = audio::playback_status();
    if (std::strcmp(position.name, s_selected_name) == 0) s_last_position = position;
    stop_locked();
    s_error = ESP_OK;
}

esp_err_t seek(uint32_t seconds) {
    Guard guard;
    if (!guard.locked()) return ESP_ERR_TIMEOUT;
    if (!s_wants_play) return ESP_ERR_INVALID_STATE;
    const auto position = audio::playback_status();
    if (position.total_seconds != 0) seconds = std::min(seconds, position.total_seconds);
    audio::seek_playback(seconds);
    return ESP_OK;
}

esp_err_t next() {
    Guard guard;
    if (!guard.locked()) return ESP_ERR_TIMEOUT;
    const uint16_t index = next_index(s_mode, s_current, s_count, false, esp_random());
    return index == kNoTrack ? (s_error = ESP_ERR_NOT_FOUND) : play_locked(index);
}

esp_err_t previous() {
    Guard guard;
    if (!guard.locked()) return ESP_ERR_TIMEOUT;
    if (s_count == 0) return s_error = ESP_ERR_NOT_FOUND;
    const uint16_t index = s_current == kNoTrack || s_current == 0 ? s_count - 1 : s_current - 1;
    return play_locked(index);
}

esp_err_t set_mode(Mode mode) {
    if (static_cast<uint8_t>(mode) > static_cast<uint8_t>(Mode::kShuffle)) return ESP_ERR_INVALID_ARG;
    Guard guard;
    if (!guard.locked()) return ESP_ERR_TIMEOUT;
    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(kNamespace, NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_u8(handle, "mode", static_cast<uint8_t>(mode));
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
    }
    if (result == ESP_OK) { s_mode = mode; s_error = ESP_OK; }
    else s_error = result;
    return result;
}

Status status() {
    Status output{};
    output.current_index = kNoTrack;
    Guard guard;
    if (!guard.locked()) { output.last_error = ESP_ERR_TIMEOUT; return output; }
    const auto transport = audio::playback_status();
    output.playback = transport;
    output.mode = s_mode;
    output.track_count = s_count;
    output.current_index = s_current;
    output.sd_online = s_sd_online && board::sd_mounted();
    output.last_error = s_error;
    output.loading = s_wants_play && (s_pending ||
        (s_worker_active && std::strcmp(transport.name, s_selected_name) != 0));
    if (std::strcmp(transport.name, s_selected_name) == 0 && transport.name[0] != '\0')
        s_last_position = transport;
    else {
        output.playback.elapsed_seconds = s_last_position.elapsed_seconds;
        output.playback.total_seconds = s_last_position.total_seconds;
    }
    std::snprintf(output.playback.name, sizeof(output.playback.name), "%s", s_selected_name);
    output.playback.state = !s_wants_play ? audio::PlaybackState::kIdle
                              : s_paused ? audio::PlaybackState::kPaused
                                         : audio::PlaybackState::kPlaying;
    return output;
}

const char* mode_name(Mode mode) {
    switch (mode) {
        case Mode::kRepeatOne: return "repeat_one";
        case Mode::kRepeatAll: return "repeat_all";
        case Mode::kShuffle: return "shuffle";
        default: return "sequence";
    }
}
}  // namespace dormhub::player
