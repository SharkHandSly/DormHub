#include <atomic>
#include <algorithm>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <iostream>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <vector>
#include "dormhub/player.hpp"
#include "dormhub/board.hpp"

namespace {
std::vector<std::string> files{"c.wav", "a.wav", "b.mp3", "ignore.txt", "folder.wav"};
size_t directory_cursor;
unsigned open_directories;
unsigned gate_after_entries;
thread_local bool scan_at_gate;
std::mutex scan_gate_mutex;
std::condition_variable scan_gate_changed;
bool scan_waiting;
bool release_scan;
size_t fail_readdir_at = SIZE_MAX;
int fail_opendir_errno;
const char* fail_stat_name;
DIR* test_opendir(const char*) {
    assert(test_sd_locked);
    assert(open_directories == 0);
    if (fail_opendir_errno != 0) { errno = fail_opendir_errno; return nullptr; }
    ++open_directories;
    directory_cursor = 0;
    return reinterpret_cast<DIR*>(1);
}
dirent* test_readdir(DIR*) {
    assert(test_sd_locked);
    static dirent item{};
    if (directory_cursor == fail_readdir_at) { errno = EIO; return nullptr; }
    if (directory_cursor >= files.size()) return nullptr;
    std::snprintf(item.d_name, sizeof(item.d_name), "%s", files[directory_cursor++].c_str());
    if (gate_after_entries != 0 && directory_cursor == gate_after_entries) scan_at_gate = true;
    return &item;
}
int test_closedir(DIR*) {
    assert(test_sd_locked && open_directories == 1);
    --open_directories;
    return 0;
}
int test_stat(const char* name, struct stat* output) {
    assert(test_sd_locked);
    if (fail_stat_name != nullptr && std::strstr(name, fail_stat_name) != nullptr) {
        errno = EIO;
        return -1;
    }
    output->st_mode = std::strstr(name, "folder.wav") ? S_IFDIR : S_IFREG;
    output->st_size = 100;
    return 0;
}
std::mutex transport_mutex;
std::condition_variable transport_changed;
uint32_t generation;
bool paused;
bool eof;
bool hold_open;
bool opening;
bool alarm;
unsigned alarm_checks_until_active;
esp_err_t decoder_error = ESP_OK;
dormhub::audio::PlaybackStatus playback{};
std::vector<std::string> started;
}

namespace dormhub::audio {
bool available() { return true; }
bool alarm_active() {
    std::lock_guard<std::mutex> lock(transport_mutex);
    if (alarm_checks_until_active != 0 && --alarm_checks_until_active == 0) alarm = true;
    return alarm;
}
bool microphone_active() { return false; }
uint32_t request_playback() {
    std::lock_guard<std::mutex> lock(transport_mutex);
    paused = false;
    ++generation;
    transport_changed.notify_all();
    return generation;
}
bool playback_request_cancelled(uint32_t ticket) {
    std::lock_guard<std::mutex> lock(transport_mutex);
    return ticket != generation;
}
esp_err_t play_wav(const char* name, uint32_t ticket) {
    std::unique_lock<std::mutex> lock(transport_mutex);
    opening = true;
    transport_changed.notify_all();
    transport_changed.wait(lock, [&] { return !hold_open || ticket != generation; });
    opening = false;
    if (ticket != generation) return ESP_ERR_INVALID_STATE;
    started.emplace_back(name);
    eof = false;
    std::snprintf(playback.name, sizeof(playback.name), "%s", name);
    playback.total_seconds = 60;
    playback.elapsed_seconds = 0;
    playback.state = paused ? PlaybackState::kPaused : PlaybackState::kPlaying;
    transport_changed.notify_all();
    transport_changed.wait(lock, [&] { return eof || ticket != generation || decoder_error != ESP_OK || alarm; });
    const esp_err_t result = ticket != generation || alarm ? ESP_ERR_INVALID_STATE : decoder_error;
    decoder_error = ESP_OK;
    if (eof) playback.elapsed_seconds = 60;
    playback.state = PlaybackState::kIdle;
    playback.name[0] = '\0';
    transport_changed.notify_all();
    return result;
}
esp_err_t play_mp3(const char* name, uint32_t ticket) { return play_wav(name, ticket); }
void stop_playback() {
    std::lock_guard<std::mutex> lock(transport_mutex);
    ++generation;
    paused = false;
    transport_changed.notify_all();
}
void pause_playback() {
    std::lock_guard<std::mutex> lock(transport_mutex);
    paused = true;
    playback.state = PlaybackState::kPaused;
}
void resume_playback() {
    std::lock_guard<std::mutex> lock(transport_mutex);
    paused = false;
    playback.state = PlaybackState::kPlaying;
}
void seek_playback(uint32_t seconds) {
    std::lock_guard<std::mutex> lock(transport_mutex);
    playback.elapsed_seconds = seconds;
}
PlaybackStatus playback_status() {
    std::lock_guard<std::mutex> lock(transport_mutex);
    return playback;
}
}

#define opendir test_opendir
#define readdir test_readdir
#define closedir test_closedir
#define stat(path, info) test_stat(path, info)
#include "../../components/dormhub_player/player.cpp"
#undef opendir
#undef readdir
#undef closedir
#undef stat

namespace {
template<class Predicate> void wait_for(Predicate predicate) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!predicate()) {
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}
size_t starts() { std::lock_guard<std::mutex> lock(transport_mutex); return started.size(); }
void finish(esp_err_t error = ESP_OK) {
    std::lock_guard<std::mutex> lock(transport_mutex);
    decoder_error = error;
    eof = error == ESP_OK;
    transport_changed.notify_all();
}
void await_track(uint16_t index, size_t at_least) {
    wait_for([=] {
        const auto state = dormhub::player::status();
        return starts() >= at_least && state.current_index == index && !state.loading &&
               state.playback.state == dormhub::audio::PlaybackState::kPlaying;
    });
}

void gate_scan_after_unlock() {
    if (!scan_at_gate) return;
    scan_at_gate = false;
    assert(!test_sd_locked);
    // A whole-directory lock would reach this hook only after enumerating
    // everything. Stop at a genuine half-scan with the SD mutex released.
    assert(directory_cursor == gate_after_entries);
    std::unique_lock<std::mutex> lock(scan_gate_mutex);
    scan_waiting = true;
    scan_gate_changed.notify_all();
    scan_gate_changed.wait(lock, [] { return release_scan; });
}

void fill_library(unsigned count) {
    files.clear();
    for (unsigned index = count; index != 0; --index) {
        char name[20]; std::snprintf(name, sizeof(name), "%03u.wav", index - 1);
        files.emplace_back(name);
    }
}

void refresh_during_playback(bool lock_timeout) {
    using namespace dormhub;
    files = {"400.wav", "250.wav", "100.wav"};
    assert(player::refresh_library() == ESP_OK);
    const size_t before = starts();
    assert(player::play_index(1) == ESP_OK); await_track(1, before + 1);
    fill_library(player::kLibraryCapacity);
    gate_after_entries = 250;
    scan_waiting = false;
    release_scan = false;
    test_sd_unlock_hook = gate_scan_after_unlock;
    std::atomic_bool reader_done{false};
    std::atomic<unsigned> sd_reads{0};
    // The decoder stub has no filesystem; this reader models its periodic SD
    // reads with the same real mutex while the service reports active playback.
    std::thread reader([&] {
        while (!reader_done) {
            assert(board::sd_lock(2000) == ESP_OK);
            ++sd_reads;
            board::sd_unlock();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    esp_err_t refreshed = ESP_FAIL;
    std::thread scanner([&] { refreshed = player::refresh_library(); });
    wait_for([] { std::lock_guard<std::mutex> lock(scan_gate_mutex); return scan_waiting; });
    const auto half = player::status();
    assert(half.track_count == 3 && half.current_index == 1);
    assert(std::strcmp(half.playback.name, "250.wav") == 0);
    assert(half.playback.state == audio::PlaybackState::kPlaying && !half.loading);
    storage::AudioEntry entry{};
    assert(player::library_entry(3, &entry) == ESP_ERR_NOT_FOUND);
    assert(open_directories == 1);
    const unsigned half_reads = sd_reads;
    wait_for([&] { return sd_reads >= half_reads + 8; });
    reader_done = true;
    reader.join();
    if (lock_timeout) test_sd_fail_next_locks = 1;
    { std::lock_guard<std::mutex> lock(scan_gate_mutex); release_scan = true; }
    scan_gate_changed.notify_all();
    scanner.join();
    test_sd_unlock_hook = nullptr;
    gate_after_entries = 0;
    assert(open_directories == 0); // Also closed under the mutex after timeout.
    assert(refreshed == (lock_timeout ? ESP_ERR_TIMEOUT : ESP_OK));
    const auto after = player::status();
    assert(after.track_count == (lock_timeout ? 3 : player::kLibraryCapacity));
    assert(after.current_index == (lock_timeout ? 1 : 250));
    assert(after.playback.state == audio::PlaybackState::kPlaying && !after.loading);
    assert(starts() == before + 1); // Refresh preserves this decoder generation.
    assert(test_heap_live.size() == 1);
    player::stop();
    wait_for([] { return player::status().playback.state == audio::PlaybackState::kIdle; });
}
}

int main(int argc, char** argv) {
    using namespace dormhub;
    using player::Mode;
    static_assert(player::kLibraryCapacity == 500);
    const bool corrupt_mode = argc > 1 && std::strcmp(argv[1], "corrupt-mode") == 0;
    const bool allocation_failure = argc > 1 && std::strcmp(argv[1], "allocation-failure") == 0;
    const bool task_failure = argc > 1 && std::strcmp(argv[1], "task-failure") == 0;
    const bool psram_fallback = argc > 1 && std::strcmp(argv[1], "psram-fallback") == 0;
    const bool scan_allocation_failure = argc > 1 && std::strcmp(argv[1], "scan-allocation-failure") == 0;
    test_saved_mode = corrupt_mode ? 255 : 3;
    if (allocation_failure || task_failure || scan_allocation_failure) {
        test_fail_all_heap = allocation_failure;
        if (scan_allocation_failure) test_successful_allocations_left = 1;
        test_task_create_fails = task_failure;
        assert(player::initialize() == ESP_ERR_NO_MEM);
        assert(test_heap_live.empty());
        test_fail_all_heap = false;
        test_successful_allocations_left = UINT32_MAX;
        test_task_create_fails = false;
        assert(player::initialize() == ESP_OK); // A failed start can be retried safely.
        assert(test_task_stack == 8192 && test_task_priority == 6 && test_task_core == 1);
        assert(player::status().track_count == 3);
        test_task_stop = true;
        test_worker.join();
        std::cout << "Player allocation/task failure releases buffers and permits retry\n";
        return 0;
    }
    test_fail_psram = psram_fallback;
    assert(player::initialize() == ESP_OK);
    assert(test_task_stack == 8192 && test_task_priority == 6 && test_task_core == 1);
    assert(test_heap_live.size() == 1); // Permanent library only; scan temporary freed.
    assert(test_psram_allocations >= 2);
    if (corrupt_mode || psram_fallback) {
        if (corrupt_mode) assert(player::status().mode == Mode::kSequence);
        if (psram_fallback) assert(test_internal_allocations >= 2);
        test_task_stop = true;
        test_worker.join();
        std::cout << "Player persisted mode or PSRAM fallback initialization passed\n";
        return 0;
    }
    assert(player::status().mode == Mode::kShuffle);
    assert(player::set_mode(Mode::kSequence) == ESP_OK);
    assert(player::status().track_count == 3);
    storage::AudioEntry entry{};
    assert(player::library_entry(0, &entry) == ESP_OK && std::strcmp(entry.name, "a.wav") == 0);
    assert(player::library_entry(1, &entry) == ESP_OK && entry.mp3);
    assert(player::library_entry(3, &entry) == ESP_ERR_NOT_FOUND);
    assert(player::status().current_index == player::kNoTrack);
    assert(player::play("../a.wav") == ESP_ERR_INVALID_ARG);
    assert(player::play("missing.wav") == ESP_ERR_NOT_FOUND);

    // Genuine EOF is handled by the firmware task without a browser poll.
    assert(player::play_index(0) == ESP_OK);
    await_track(0, 1);
    finish(); await_track(1, 2);
    finish(); await_track(2, 3);
    finish();
    wait_for([] { return player::status().playback.state == audio::PlaybackState::kIdle; });
    assert(starts() == 3 && player::status().last_error == ESP_OK);
    assert(player::status().playback.elapsed_seconds == 60);

    // The SD can disappear after a decoder reports genuine EOF but before
    // the following track starts. No decoder remains after that rejection.
    assert(player::set_mode(Mode::kRepeatAll) == ESP_OK);
    size_t eof_rejections = starts();
    assert(player::play_index(0) == ESP_OK); await_track(0, eof_rejections + 1);
    test_sd_online = false;
    finish();
    wait_for([] { return player::status().last_error == ESP_ERR_NOT_FOUND; });
    assert(player::status().playback.state == audio::PlaybackState::kIdle);
    assert(!player::status().loading && !player::status().sd_online);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    assert(starts() == eof_rejections + 1);
    test_sd_online = true;
    assert(player::refresh_library() == ESP_OK);

    // An alarm appearing between worker's EOF interruption check and its
    // automatic play reservation must stop instead of publishing playing.
    eof_rejections = starts();
    assert(player::play_index(0) == ESP_OK); await_track(0, eof_rejections + 1);
    { std::lock_guard<std::mutex> lock(transport_mutex); alarm_checks_until_active = 2; }
    finish();
    wait_for([] { return player::status().last_error == ESP_ERR_INVALID_STATE; });
    assert(player::status().playback.state == audio::PlaybackState::kIdle);
    assert(!player::status().loading);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    assert(starts() == eof_rejections + 1);
    { std::lock_guard<std::mutex> lock(transport_mutex); alarm = false; }
    // Keep later assertions about exact starts independent of these two cases.
    { std::lock_guard<std::mutex> lock(transport_mutex); started.resize(3); }

    assert(player::set_mode(Mode::kRepeatOne) == ESP_OK);
    assert(test_saved_mode == 1);
    assert(player::play_index(1) == ESP_OK); await_track(1, 4);
    assert(player::pause() == ESP_OK);
    assert(player::status().playback.state == audio::PlaybackState::kPaused);
    assert(player::seek(30) == ESP_OK && player::status().playback.elapsed_seconds == 30);
    assert(player::resume() == ESP_OK);
    finish(); await_track(1, 5);
    assert(player::next() == ESP_OK); await_track(2, 6);
    assert(player::previous() == ESP_OK); await_track(1, 7);
    player::stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    assert(starts() == 7 && player::status().playback.state == audio::PlaybackState::kIdle);

    assert(player::set_mode(Mode::kRepeatAll) == ESP_OK);
    assert(player::play_index(2) == ESP_OK); await_track(2, 8);
    finish(); await_track(0, 9);
    player::stop();
    assert(player::set_mode(Mode::kShuffle) == ESP_OK);
    assert(player::play_index(0) == ESP_OK); await_track(0, 10);
    finish();
    wait_for([] { return starts() >= 11 && !player::status().loading; });
    assert(player::status().current_index != 0);
    player::stop();

    // A stop during opening must not revive after open finishes. Repeated
    // rapid choices likewise replace queued work with the final choice.
    { std::lock_guard<std::mutex> lock(transport_mutex); hold_open = true; }
    assert(player::play_index(0) == ESP_OK);
    wait_for([] { std::lock_guard<std::mutex> lock(transport_mutex); return opening; });
    assert(player::status().loading);
    const size_t before = starts();
    player::stop();
    { std::lock_guard<std::mutex> lock(transport_mutex); hold_open = false; transport_changed.notify_all(); }
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    assert(starts() == before);
    { std::lock_guard<std::mutex> lock(transport_mutex); hold_open = true; }
    assert(player::play_index(0) == ESP_OK);
    wait_for([] { std::lock_guard<std::mutex> lock(transport_mutex); return opening; });
    assert(player::play_index(1) == ESP_OK);
    assert(player::play_index(2) == ESP_OK);
    { std::lock_guard<std::mutex> lock(transport_mutex); hold_open = false; transport_changed.notify_all(); }
    await_track(2, before + 1);
    assert(starts() == before + 1);

    // Decode failure and an alarm interruption stop every repeat mode rather
    // than spinning forever on a failed track or silently skipping it.
    finish(ESP_ERR_NOT_SUPPORTED);
    wait_for([] { return player::status().last_error == ESP_ERR_NOT_SUPPORTED; });
    const size_t failed = starts();
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    assert(starts() == failed && player::status().playback.state == audio::PlaybackState::kIdle);
    assert(player::play_index(0) == ESP_OK); await_track(0, failed + 1);
    { std::lock_guard<std::mutex> lock(transport_mutex); alarm = true; transport_changed.notify_all(); }
    wait_for([] { return player::status().last_error == ESP_ERR_INVALID_STATE; });
    { std::lock_guard<std::mutex> lock(transport_mutex); alarm = false; }
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    assert(starts() == failed + 1);

    test_nvs_error = ESP_FAIL;
    assert(player::set_mode(Mode::kSequence) == ESP_FAIL);
    assert(player::status().mode == Mode::kShuffle && test_saved_mode == 3);
    test_nvs_error = ESP_OK;
    assert(player::set_mode(static_cast<Mode>(99)) == ESP_ERR_INVALID_ARG);
    test_sd_lock_result = ESP_ERR_TIMEOUT;
    assert(player::refresh_library() == ESP_ERR_TIMEOUT && player::status().track_count == 3);
    test_sd_lock_result = ESP_OK;
    test_sd_online = false;
    assert(player::refresh_library() == ESP_ERR_NOT_FOUND);
    assert(!player::status().sd_online && player::status().track_count == 0);
    assert(player::toggle() == ESP_ERR_NOT_FOUND);
    test_sd_online = true;
    files.clear();
    assert(player::refresh_library() == ESP_OK);
    assert(player::status().track_count == 0 && player::status().sd_online);
    assert(player::toggle() == ESP_ERR_NOT_FOUND);
    assert(player::next() == ESP_ERR_NOT_FOUND);
    fill_library(550);
    assert(player::refresh_library() == ESP_OK && player::status().track_count == 500);
    for (unsigned index = 0; index < 500; ++index) {
        char name[20]; std::snprintf(name, sizeof(name), "%03u.wav", index);
        assert(player::library_entry(index, &entry) == ESP_OK && std::strcmp(entry.name, name) == 0);
    }
    assert(player::library_entry(500, &entry) == ESP_ERR_NOT_FOUND);
    assert(player::play_index(500) == ESP_ERR_INVALID_ARG);
    std::reverse(files.begin(), files.end());
    assert(player::refresh_library() == ESP_OK);
    assert(player::library_entry(499, &entry) == ESP_OK && std::strcmp(entry.name, "499.wav") == 0);
    assert(player::play_index(40) == ESP_OK); await_track(40, failed + 2);
    files.erase(std::find(files.begin(), files.end(), "020.wav"));
    assert(player::refresh_library() == ESP_OK);
    assert(player::status().current_index == 39);
    assert(std::strcmp(player::status().playback.name, "040.wav") == 0);
    files.erase(std::find(files.begin(), files.end(), "040.wav"));
    assert(player::refresh_library() == ESP_OK);
    assert(player::status().current_index == player::kNoTrack);
    assert(player::status().playback.state == audio::PlaybackState::kIdle);

    // At 500 entries the last index is still addressable, EOF in sequence
    // stops there, and explicit next/previous wrap without 8-bit truncation.
    fill_library(500);
    assert(player::refresh_library() == ESP_OK);
    assert(player::set_mode(Mode::kSequence) == ESP_OK);
    size_t capacity_starts = starts();
    assert(player::play_index(499) == ESP_OK); await_track(499, ++capacity_starts);
    finish();
    wait_for([] { return player::status().playback.state == audio::PlaybackState::kIdle; });
    assert(player::status().current_index == 499 && starts() == capacity_starts);
    assert(player::next() == ESP_OK); await_track(0, ++capacity_starts);
    assert(player::previous() == ESP_OK); await_track(499, ++capacity_starts);
    assert(player::set_mode(Mode::kRepeatAll) == ESP_OK);
    finish(); await_track(0, ++capacity_starts);
    assert(player::set_mode(Mode::kRepeatOne) == ESP_OK);
    assert(player::previous() == ESP_OK); await_track(499, ++capacity_starts);
    finish(); await_track(499, ++capacity_starts);
    assert(player::set_mode(Mode::kShuffle) == ESP_OK);
    finish();
    ++capacity_starts;
    wait_for([&] { return starts() >= capacity_starts && !player::status().loading; });
    assert(player::status().current_index < 500 && player::status().current_index != 499);
    player::stop();
    wait_for([] { return player::status().playback.state == audio::PlaybackState::kIdle; });

    // Scan allocation failure and an SD read error keep the complete old
    // library and active selection, rather than publishing a partial result.
    assert(player::play_index(250) == ESP_OK); await_track(250, ++capacity_starts);
    test_fail_all_heap = true;
    assert(player::refresh_library() == ESP_ERR_NO_MEM);
    test_fail_all_heap = false;
    assert(player::status().track_count == 500 && player::status().current_index == 250);
    assert(player::status().playback.state == audio::PlaybackState::kPlaying);
    fail_opendir_errno = ENOMEM;
    assert(player::refresh_library() == ESP_ERR_NO_MEM);
    fail_opendir_errno = 0;
    assert(player::status().track_count == 500 && player::status().current_index == 250);
    assert(player::status().playback.state == audio::PlaybackState::kPlaying);
    fail_readdir_at = 100;
    assert(player::refresh_library() == ESP_FAIL);
    fail_readdir_at = SIZE_MAX;
    assert(player::status().track_count == 500 && player::status().current_index == 250);
    assert(player::status().playback.state == audio::PlaybackState::kPlaying);
    assert(open_directories == 0 && test_heap_live.size() == 1);
    fail_stat_name = "123.wav";
    assert(player::refresh_library() == ESP_FAIL);
    fail_stat_name = nullptr;
    assert(player::status().track_count == 500 && player::status().current_index == 250);
    assert(player::status().playback.state == audio::PlaybackState::kPlaying);
    assert(open_directories == 0 && test_heap_live.size() == 1);
    player::stop();
    wait_for([] { return player::status().playback.state == audio::PlaybackState::kIdle; });
    assert(player::set_mode(Mode::kSequence) == ESP_OK);
    refresh_during_playback(false);
    refresh_during_playback(true);

    // Common UTF-8 song titles can exceed the old 95-byte buffer while still
    // fitting the IDF directory API. Keep the exact name across scan and EOF.
    std::string chinese_name;
    for (unsigned index = 0; index < 40; ++index) chinese_name += "中";
    chinese_name += ".mp3";
    assert(chinese_name.size() == 124);
    files = {chinese_name};
    assert(player::refresh_library() == ESP_OK && player::status().track_count == 1);
    assert(player::library_entry(0, &entry) == ESP_OK && chinese_name == entry.name && entry.mp3);
    assert(player::set_mode(Mode::kSequence) == ESP_OK);
    const size_t utf8_start = starts();
    assert(player::play(chinese_name.c_str()) == ESP_OK); await_track(0, utf8_start + 1);
    assert(chinese_name == player::status().playback.name);
    finish();
    wait_for([] { return player::status().playback.state == audio::PlaybackState::kIdle; });
    assert(chinese_name == player::status().playback.name);
    assert(player::status().playback.elapsed_seconds == 60 && player::status().last_error == ESP_OK);
    const std::string oversized_name = std::string(252, 'x') + ".mp3";
    assert(oversized_name.size() == 256 && player::play(oversized_name.c_str()) == ESP_ERR_INVALID_ARG);

    player::stop();
    test_task_stop = true;
    test_worker.join();
    std::cout << "Player 500-track sorting, EOF, modes, cancellation, parallel SD refresh and failure tests passed\n";
}
