// Tests the production producer/consumer and codecs, including dr_mp3, rather
// than a second implementation of the queue. Only hardware/RTOS/file I/O is fake.
#include "pipeline_host.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "../../components/dormhub_audio/audio.cpp"

namespace pipeline_host {
constexpr int kClockScale = 4;
const auto started = Clock::now();
std::atomic_bool shutdown{false};
thread_local Task *current_task = nullptr;
int64_t NowUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() -
                                                               started).count() * kClockScale;
}
void SleepUs(int64_t us) {
    std::this_thread::sleep_for(std::chrono::microseconds(std::max<int64_t>(1, us / kClockScale)));
}
std::vector<std::unique_ptr<Task>> tasks;
std::vector<std::unique_ptr<Semaphore>> semaphores;
std::atomic_uint notification_waits{0};
}

namespace {
namespace audio = dormhub::audio;
using pipeline_host::NowUs;
using pipeline_host::SleepUs;

void Require(bool condition, const char *message) {
    if (!condition) { std::fprintf(stderr, "FAIL audio pipeline: %s\n", message); std::abort(); }
}
template<class Predicate> void Wait(Predicate predicate, const char *message) {
    const auto limit = pipeline_host::Clock::now() + std::chrono::seconds(5);
    while (!predicate()) {
        Require(pipeline_host::Clock::now() < limit, message);
        SleepUs(1000);
    }
}
struct IoState {
    struct File { size_t reads{}; bool failed{}; };
    std::mutex mutex;
    std::map<FILE *, File> files;
    std::set<size_t> delayed_reads;
    size_t failed_read{};
    std::atomic_uint delayed{0};
    std::atomic_bool reading_delayed{false};
} io;
std::string fixture_directory;
std::timed_mutex sd_mutex;

struct CodecState {
    std::mutex mutex;
    std::condition_variable condition;
    esp_codec_dev_sample_info_t info{};
    std::vector<int16_t> samples;
    uint64_t writes{};
    uint64_t accepted_frames{};
    uint64_t fail_at_write{};
    int64_t queued_until{};
    int64_t last_file_write{};
    int64_t last_file_close{};
    uint32_t overflows{};
    bool open{};
    bool block_writes{};
    std::atomic_bool in_write{false};
    std::atomic_uint writes_during_sd{0};
} codec;

void ClearCapture(bool block = false) {
    std::lock_guard<std::mutex> lock(codec.mutex);
    codec.samples.clear(); codec.writes = codec.accepted_frames = 0;
    codec.fail_at_write = 0; codec.block_writes = block;
    codec.last_file_write = codec.last_file_close = 0;
    codec.writes_during_sd = 0;
    std::lock_guard<std::mutex> io_lock(io.mutex);
    io.delayed_reads.clear(); io.failed_read = 0; io.delayed = 0;
}
void ReleaseWrites() {
    { std::lock_guard<std::mutex> lock(codec.mutex); codec.block_writes = false; }
    codec.condition.notify_all();
}
std::vector<int16_t> Captured() {
    std::lock_guard<std::mutex> lock(codec.mutex); return codec.samples;
}
uint64_t Writes() { std::lock_guard<std::mutex> lock(codec.mutex); return codec.writes; }
struct QueueState { size_t count; uint64_t frames; uint32_t epoch; bool eof; bool ready; };
QueueState Queue() {
    audio::lock_pcm();
    QueueState state{audio::s_pcm->ring.count(), audio::s_pcm->ring.queued_frames(),
                     audio::s_pcm->epoch, audio::s_pcm->eof, audio::s_pcm->ready};
    audio::unlock_pcm(); return state;
}

struct Wav { std::string name; std::vector<int16_t> samples; uint32_t rate; uint16_t channels; };
Wav MakeWav(const char *name, uint32_t frames, uint32_t rate = 48000, uint16_t channels = 2) {
    Wav wav{name, {}, rate, channels};
    wav.samples.resize(static_cast<size_t>(frames) * channels);
    for (uint32_t frame = 0; frame < frames; ++frame) {
        for (uint16_t channel = 0; channel < channels; ++channel) {
            wav.samples[static_cast<size_t>(frame) * channels + channel] =
                static_cast<int16_t>((static_cast<uint64_t>(frame) * 23 + channel * 1117) % 60000 - 30000);
        }
    }
    std::ofstream file(fixture_directory + "/" + name, std::ios::binary);
    auto u16 = [&](uint16_t value) { file.put(value & 255); file.put(value >> 8); };
    auto u32 = [&](uint32_t value) { for (int i = 0; i < 4; ++i) file.put((value >> (i * 8)) & 255); };
    const uint32_t bytes = frames * channels * 2;
    file.write("RIFF", 4); u32(36 + bytes); file.write("WAVEfmt ", 8); u32(16);
    u16(1); u16(channels); u32(rate); u32(rate * channels * 2);
    u16(channels * 2); u16(16); file.write("data", 4); u32(bytes);
    file.write(reinterpret_cast<const char *>(wav.samples.data()), bytes);
    Require(file.good(), "fixture WAV could not be written");
    return wav;
}
std::future<esp_err_t> StartWav(const Wav &wav) {
    return std::async(std::launch::async, [name = wav.name] { return audio::play_wav(name.c_str()); });
}
esp_err_t Finished(std::future<esp_err_t> &future) {
    Require(future.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
            "producer did not finish (deadlock/EOF drain)");
    return future.get();
}
bool Pending(std::future<esp_err_t> &future) {
    return future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready;
}

void TestNaturalEof() {
    ClearCapture();
    auto wav = MakeWav("partial.wav", 737);
    auto play = StartWav(wav);
    Require(Finished(play) == ESP_OK, "short partial WAV EOF failed");
    Require(Captured() == wav.samples, "short EOF did not drain exact PCM tail");
    Require(audio::playback_status().elapsed_seconds == 0, "short track position was producer time");
    {
        std::lock_guard<std::mutex> lock(codec.mutex);
        Require(codec.last_file_close - codec.last_file_write >= 29000,
                "codec closed before final DMA tail drained");
    }
    std::puts("PASS actual WAV short EOF/partial-block/DMA drain");
}

void TestPausedFullSeekStop() {
    ClearCapture(true);
    auto wav = MakeWav("full.wav", 12 * 8000, 8000, 1);
    auto play = StartWav(wav);
    Wait([] { return Queue().count == 32 && codec.in_write; }, "PCM queue never filled while consumer held head");
    Require(audio::playback_status().elapsed_seconds == 0,
            "producer advanced elapsed before codec consumed PCM");
    audio::pause_playback(); ReleaseWrites();
    Wait([] { return !codec.in_write && Queue().count >= 31; }, "paused-full queue lost more than leased block");
    // The one write already holding the playback mutex may finish after pause.
    // A producer that had already read block 33 can fill its freed slot; a
    // producer paused before reading it retains 31 instead. Let that settle.
    SleepUs(30000);
    const auto paused = Queue(); const auto writes = Writes();
    SleepUs(150000);
    Require(Queue().count == paused.count && Queue().frames == paused.frames && Writes() == writes,
            "pause consumed or discarded queued audio");
    audio::seek_playback(5);
    Wait([] { return audio::playback_status().elapsed_seconds == 5 && Queue().count == 0; },
         "seek while paused-full did not reset epoch/position");
    Require(Pending(play), "paused seek ended playback");
    ClearCapture(); audio::resume_playback();
    Wait([] { return Writes() >= 3; }, "resume after full paused seek failed");
    audio::pause_playback();
    Wait([] { return !codec.in_write; }, "pause did not settle current write");
    const auto after_seek = Captured();
    Require(!after_seek.empty() && std::equal(after_seek.begin(), after_seek.end(),
                wav.samples.begin() + 5 * wav.rate), "seek resumed old/misordered PCM");
    audio::stop_playback();
    Require(Finished(play) == ESP_ERR_INVALID_STATE, "paused seek/stop lost cancellation");
    Require(Queue().count == 0, "stop retained queued samples");

    ClearCapture(true); play = StartWav(wav);
    Wait([] { return Queue().count == 32 && codec.in_write; }, "second full queue did not fill");
    audio::pause_playback(); ReleaseWrites();
    Wait([] { return !codec.in_write && Queue().count >= 31; }, "paused full stop did not settle");
    audio::stop_playback();
    Require(Finished(play) == ESP_ERR_INVALID_STATE && Queue().count == 0,
            "stop deadlocked on paused-full queue");
    std::puts("PASS actual WAV producer/consumer elapsed and paused-full seek/stop");
}

void TestEofControls() {
    auto short_wav = MakeWav("tail.wav", 128);
    for (bool stop : {false, true}) {
        ClearCapture(true); auto play = StartWav(short_wav);
        Wait([] { return Queue().eof && codec.in_write; }, "short WAV never entered EOF drain");
        audio::pause_playback(); ReleaseWrites();
        Wait([] { return Queue().count == 0 && !codec.in_write; }, "EOF tail did not enter DMA wait");
        SleepUs(150000);
        Require(Pending(play), "EOF drain ignored pause with empty queue");
        if (stop) audio::stop_playback(); else audio::resume_playback();
        Require(Finished(play) == (stop ? ESP_ERR_INVALID_STATE : ESP_OK),
                "EOF pause/resume or stop failed");
        Require(Captured() == short_wav.samples, "short EOF controls changed PCM tail");
    }

    ClearCapture(); auto wav = MakeWav("eof-seek.wav", 100800);
    auto play = StartWav(wav);
    Wait([] { return Queue().eof && Queue().count > 0; }, "WAV EOF drain was not observable");
    audio::pause_playback(); audio::seek_playback(0);
    Wait([] { return Queue().count == 0 && !Queue().eof &&
                     audio::playback_status().elapsed_seconds == 0; }, "seek was lost during EOF drain");
    Require(Pending(play), "EOF drain seek closed codec");
    ClearCapture(); audio::resume_playback();
    Require(Finished(play) == ESP_OK, "WAV EOF seek did not complete replay");
    Require(Captured() == wav.samples, "EOF seek replay omitted/repeated PCM");
    std::puts("PASS actual WAV EOF-drain empty pause/resume/stop and queued seek/replay");
}

void TestSlowSdAndFailures() {
    ClearCapture(); auto wav = MakeWav("jitter.wav", 144000);
    { std::lock_guard<std::mutex> lock(io.mutex); io.delayed_reads = {16, 37, 65, 96, 131, 174, 218, 259}; }
    auto play = StartWav(wav);
    Require(Finished(play) == ESP_OK && Captured() == wav.samples,
            "90ms SD-read jitter changed/dropped PCM");
    Require(io.delayed == 8 && codec.writes_during_sd > 0,
            "codec consumer did not run independently during delayed SD reads");
    Require(audio::stream_diagnostics().max_sd_read_us >= 90000,
            "real producer did not see injected 90ms read delay");
    Require(audio::stream_diagnostics().refill_overflows == 0,
            "prefilled PCM could not bridge 90ms SD delays");

    ClearCapture(); { std::lock_guard<std::mutex> lock(codec.mutex); codec.fail_at_write = 3; }
    play = StartWav(wav);
    Require(Finished(play) == ESP_FAIL, "consumer codec failure was not returned to producer");
    ClearCapture(); { std::lock_guard<std::mutex> lock(io.mutex); io.failed_read = 40; }
    play = StartWav(wav);
    Require(Finished(play) == ESP_FAIL, "SD read failure did not stop playback");

    ClearCapture(); { std::lock_guard<std::mutex> lock(io.mutex); io.delayed_reads = {1}; }
    play = StartWav(wav);
    Wait([] { return io.reading_delayed.load(); }, "file-open cancellation delay was not reached");
    audio::stop_playback();
    Require(Finished(play) == ESP_ERR_INVALID_STATE && Writes() == 0,
            "stop during file open was lost");
    ClearCapture(); auto replay = MakeWav("replay.wav", 2000); play = StartWav(replay);
    Require(Finished(play) == ESP_OK && Captured() == replay.samples,
            "playback could not restart after error/cancellation");
    std::puts("PASS actual WAV 90ms SD isolation, codec/read failure, open cancellation and replay");
}

void TestDiagnosticsAndStaleReset() {
    ClearCapture();
    const auto ticket = audio::request_playback();
    audio::PlaybackReservation reservation(ticket);
    Require(reservation.acquired(), "manual pipeline reservation failed");
    esp_codec_dev_sample_info_t info{16, 2, 0, 48000, 0};
    audio::lock_playback(); esp_codec_dev_close(audio::s_playback);
    esp_codec_dev_open(audio::s_playback, &info); audio::unlock_playback();
    uint32_t epoch{};
    Require(audio::begin_pcm(ticket, 48000, 1, epoch), "manual begin failed");
    int16_t block[1152 * 2]{}; esp_err_t error = ESP_OK;
    Require(audio::queue_pcm(block, sizeof(block), 1152, 1152, ticket, epoch, error) ==
            audio::PcmResult::kDone, "first diagnostic block failed");
    Wait([] { return Queue().count == 0 && Writes() == 1; }, "diagnostic consumer did not write");
    SleepUs(110000);
    Require(audio::queue_pcm(block, sizeof(block), 1152, 2304, ticket, epoch, error) ==
            audio::PcmResult::kDone, "second diagnostic block failed");
    Wait([] { return Queue().count == 0 && Writes() == 2; }, "second diagnostic write missing");
    Require(audio::stream_diagnostics().max_feed_gap_us >= 90000 &&
            audio::stream_diagnostics().refill_overflows > 0,
            "ordinary starvation was hidden by timing suspension");

    audio::pause_playback();
    Require(audio::queue_pcm(block, sizeof(block), 1152, 3456, ticket, epoch, error) ==
            audio::PcmResult::kDone, "paused diagnostic queue failed");
    const auto before = Queue();
    audio::discard_pcm(false, epoch - 1);
    Require(Queue().count == before.count && Queue().epoch == before.epoch,
            "late old-epoch discard erased a newer session");
    SleepUs(110000); const auto before_resume = audio::stream_diagnostics();
    audio::resume_playback();
    Wait([] { return Queue().count == 0 && Writes() == 3; }, "resume did not consume retained block");
    const auto after_resume = audio::stream_diagnostics();
    Require(after_resume.refill_overflows == before_resume.refill_overflows,
            "intentional pause counted as underrun");
    Require(after_resume.max_feed_gap_us == before_resume.max_feed_gap_us,
            "intentional pause counted as feed gap");
    audio::pause_playback(); audio::seek_playback(0);
    uint32_t seek_epoch = epoch;
    Require(audio::take_seek_target(seek_epoch) == 0,
            "manual diagnostic seek request vanished");
    Require(audio::reset_pcm_after_seek(seek_epoch, 0), "diagnostic seek reset failed");
    epoch = seek_epoch;
    SleepUs(250000);
    Require(audio::queue_pcm(block, sizeof(block), 1152, 1152, ticket, epoch, error) ==
            audio::PcmResult::kDone, "new-epoch diagnostic block failed");
    audio::resume_playback();
    Wait([] { return Queue().count == 0 && Writes() == 4; }, "seek did not resume new PCM epoch");
    Require(audio::stream_diagnostics().max_feed_gap_us == after_resume.max_feed_gap_us &&
            audio::stream_diagnostics().refill_overflows == after_resume.refill_overflows,
            "intentional seek wait counted as starvation");
    Require(audio::drain_pcm(ticket, epoch, error) == audio::PcmResult::kDone,
            "manual pipeline drain failed");
    audio::end_pcm();
    std::puts("PASS actual starvation diagnostics, pause/seek exclusion and stale discard protection");
}

void TestAlarmAndSupersession() {
    auto wav = MakeWav("interrupted.wav", 144000);
    ClearCapture(true); auto play = StartWav(wav);
    Wait([] { return Queue().count == 32 && codec.in_write; }, "alarm target queue did not fill");
    auto alarm = std::async(std::launch::async, [] { audio::set_alarm(true); });
    Wait([] { return audio::alarm_active(); }, "alarm did not interrupt transport");
    ReleaseWrites();
    Require(Finished(play) == ESP_ERR_INVALID_STATE, "alarm did not cancel active producer");
    Require(alarm.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
            "alarm reset deadlocked on leased PCM");
    alarm.get(); Require(Queue().count == 0, "alarm retained old audio");
    audio::set_alarm(false);

    ClearCapture(true); play = StartWav(wav);
    Wait([] { return Queue().count == 32 && codec.in_write; }, "superseded target queue did not fill");
    const uint32_t replacement_ticket = audio::request_playback();
    ReleaseWrites();
    Require(Finished(play) == ESP_ERR_INVALID_STATE, "new play request did not cancel old producer");
    ClearCapture(); auto replacement = MakeWav("replacement.wav", 2000);
    play = std::async(std::launch::async, [&] {
        return audio::play_wav(replacement.name.c_str(), replacement_ticket);
    });
    Require(Finished(play) == ESP_OK && Captured() == replacement.samples,
            "reserved replacement ticket could not start after cancellation");
    std::puts("PASS actual alarm cancellation, head-lease reset and newer play-request replacement");
}

void TestMp3(const char *fixture) {
    std::filesystem::copy_file(fixture, fixture_directory + "/sine.mp3",
                              std::filesystem::copy_options::overwrite_existing);
    std::ifstream file(fixture, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), {});
    auto decoder = std::make_unique<drmp3>();
    Require(drmp3_init_memory(decoder.get(), bytes.data(), bytes.size(), nullptr), "MP3 fixture init failed");
    std::vector<int16_t> expected, block(1152 * 2);
    while (const auto frames = drmp3_read_pcm_frames_s16(decoder.get(), 1152, block.data()))
        expected.insert(expected.end(), block.begin(), block.begin() + frames * decoder->channels);
    drmp3_uninit(decoder.get());
    ClearCapture(); auto play = std::async(std::launch::async, [] { return audio::play_mp3("sine.mp3"); });
    Require(Finished(play) == ESP_OK, "actual MP3 producer EOF failed");
    Require(Captured() == expected, "MP3 pipeline altered/dropped decoded PCM");
    std::puts("PASS actual MP3 decode/queue/consumer/natural EOF exact PCM");
}
}  // namespace

SemaphoreHandle_t xSemaphoreCreateMutex() {
    pipeline_host::semaphores.push_back(std::make_unique<pipeline_host::Semaphore>());
    return pipeline_host::semaphores.back().get();
}
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *storage) { return storage; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t ticks) {
    if (ticks == portMAX_DELAY) { semaphore->mutex.lock(); return pdTRUE; }
    return semaphore->mutex.try_lock_for(std::chrono::microseconds(
        static_cast<int64_t>(ticks) * 10000 / pipeline_host::kClockScale)) ? pdTRUE : pdFALSE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t semaphore) { semaphore->mutex.unlock(); return pdTRUE; }
BaseType_t xTaskCreatePinnedToCore(void (*entry)(void *), const char *, uint32_t stack,
                                 void *arg, UBaseType_t priority, TaskHandle_t *handle, BaseType_t core) {
    Require(stack == 4096 && priority == 7 && core == 1, "unexpected audio consumer task configuration");
    auto task = std::make_unique<pipeline_host::Task>(); auto *pointer = task.get(); *handle = pointer;
    pointer->thread = std::thread([=] {
        pipeline_host::current_task = pointer;
        try { entry(arg); } catch (const pipeline_host::TaskShutdown &) {}
    });
    pipeline_host::tasks.push_back(std::move(task)); return pdPASS;
}
BaseType_t xTaskNotifyGive(TaskHandle_t task) {
    { std::lock_guard<std::mutex> lock(task->mutex); ++task->notifications; }
    task->condition.notify_one(); return pdPASS;
}
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks) {
    ++pipeline_host::notification_waits;
    auto *task = pipeline_host::current_task; Require(task != nullptr, "notify wait outside task");
    std::unique_lock<std::mutex> lock(task->mutex);
    task->condition.wait_for(lock, std::chrono::microseconds(
        static_cast<int64_t>(ticks) * 10000 / pipeline_host::kClockScale),
        [&] { return task->notifications != 0 || pipeline_host::shutdown; });
    if (pipeline_host::shutdown) throw pipeline_host::TaskShutdown{};
    const uint32_t count = task->notifications;
    if (clear) task->notifications = 0; else if (count != 0) --task->notifications;
    return count;
}
void vTaskDelay(TickType_t ticks) { SleepUs(static_cast<int64_t>(ticks) * 10000); }
int init_codec(codec_init_cfg_t *) { return 0; }
esp_codec_dev_handle_t get_playback_handle() { return reinterpret_cast<void *>(1); }
esp_codec_dev_handle_t get_record_handle() { return reinterpret_cast<void *>(2); }
uint32_t get_playback_refill_overflows() { std::lock_guard<std::mutex> lock(codec.mutex); return codec.overflows; }
int esp_codec_dev_open(esp_codec_dev_handle_t, esp_codec_dev_sample_info_t *info) {
    std::lock_guard<std::mutex> lock(codec.mutex);
    codec.info = *info; codec.open = true; codec.queued_until = 0; return ESP_CODEC_DEV_OK;
}
int esp_codec_dev_close(esp_codec_dev_handle_t) {
    std::lock_guard<std::mutex> lock(codec.mutex);
    if (codec.info.sample_rate != 16000) codec.last_file_close = NowUs();
    codec.open = false; codec.queued_until = 0; return ESP_CODEC_DEV_OK;
}
int esp_codec_dev_write(esp_codec_dev_handle_t, void *data, int bytes) {
    Require(bytes > 0 && bytes % 2 == 0, "codec received invalid sample bytes");
    std::vector<int16_t> leased(static_cast<int16_t *>(data), static_cast<int16_t *>(data) + bytes / 2);
    std::unique_lock<std::mutex> lock(codec.mutex);
    Require(codec.open, "codec write raced close"); codec.in_write = true;
    codec.condition.wait(lock, [] { return !codec.block_writes; });
    const uint32_t rate = codec.info.sample_rate, channels = codec.info.channel;
    const uint64_t frames = bytes / (channels * 2);
    const int64_t now = NowUs();
    if (codec.queued_until != 0 && now > codec.queued_until + 10000)
        codec.overflows += static_cast<uint32_t>((now - codec.queued_until) * rate / 240000000);
    const int64_t end = std::max(now, codec.queued_until) + (frames * 1000000 + rate - 1) / rate;
    const int64_t wait = std::max<int64_t>(0, end - now - (1440LL * 1000000 + rate - 1) / rate);
    lock.unlock(); if (wait != 0) SleepUs(wait); lock.lock();
    Require(std::memcmp(leased.data(), data, bytes) == 0, "producer/reset overwrote leased PCM slot");
    ++codec.writes;
    if (codec.fail_at_write != 0 && codec.writes == codec.fail_at_write) {
        codec.in_write = false; return ESP_FAIL;
    }
    codec.queued_until = end; codec.last_file_write = NowUs();
    codec.accepted_frames += frames;
    codec.samples.insert(codec.samples.end(), leased.begin(), leased.end());
    if (io.reading_delayed) ++codec.writes_during_sd;
    codec.in_write = false; return ESP_CODEC_DEV_OK;
}
int esp_codec_dev_read(esp_codec_dev_handle_t, void *, int) { return ESP_FAIL; }
int esp_codec_dev_set_out_vol(esp_codec_dev_handle_t, int) { return ESP_CODEC_DEV_OK; }
int esp_codec_dev_set_out_mute(esp_codec_dev_handle_t, bool) { return ESP_CODEC_DEV_OK; }
namespace dormhub::board {
esp_err_t sd_lock(uint32_t ms) {
    return sd_mutex.try_lock_for(std::chrono::microseconds(ms * 1000LL / pipeline_host::kClockScale))
               ? ESP_OK : ESP_ERR_TIMEOUT;
}
void sd_unlock() { sd_mutex.unlock(); }
}
extern "C" FILE *__real_fopen(const char *, const char *);
extern "C" size_t __real_fread(void *, size_t, size_t, FILE *);
extern "C" int __real_fclose(FILE *);
extern "C" int __real_ferror(FILE *);
extern "C" FILE *__wrap_fopen(const char *path, const char *mode) {
    constexpr char prefix[] = "/sdcard/assets/audio/";
    const bool audio_file = std::strncmp(path, prefix, sizeof(prefix) - 1) == 0;
    const auto mapped = audio_file ? fixture_directory + "/" + (path + sizeof(prefix) - 1) : path;
    FILE *file = __real_fopen(mapped.c_str(), mode);
    if (file != nullptr && audio_file) { std::lock_guard<std::mutex> lock(io.mutex); io.files.emplace(file, IoState::File{}); }
    return file;
}
extern "C" size_t __wrap_fread(void *data, size_t size, size_t count, FILE *file) {
    bool delayed = false, failed = false;
    {
        std::lock_guard<std::mutex> lock(io.mutex); const auto found = io.files.find(file);
        if (found != io.files.end()) {
            const size_t read = ++found->second.reads;
            delayed = io.delayed_reads.count(read) != 0;
            failed = io.failed_read != 0 && read == io.failed_read;
            if (failed) found->second.failed = true;
        }
    }
    if (delayed) { io.reading_delayed = true; ++io.delayed; SleepUs(90000); io.reading_delayed = false; }
    return failed ? 0 : __real_fread(data, size, count, file);
}
// Ubuntu's default _FORTIFY_SOURCE rewrites statically sized WAV reads. Route
// both entry points through the same fault injector instead of silently testing
// only unfortified MP3 callback reads.
extern "C" size_t __wrap___fread_chk(void *data, size_t capacity, size_t size,
                                     size_t count, FILE *file) {
    Require(size == 0 || count <= capacity / size, "fortified fread buffer overflow");
    return __wrap_fread(data, size, count, file);
}
extern "C" int __wrap_ferror(FILE *file) {
    std::lock_guard<std::mutex> lock(io.mutex); const auto found = io.files.find(file);
    return found != io.files.end() && found->second.failed ? 1 : __real_ferror(file);
}
extern "C" int __wrap_fclose(FILE *file) {
    { std::lock_guard<std::mutex> lock(io.mutex); io.files.erase(file); }
    return __real_fclose(file);
}

int main(int argc, char **argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Require(argc == 2, "pass the committed original MP3 fixture path");
    char directory[] = "/tmp/dormhub-audio-pipeline-XXXXXX";
    Require(mkdtemp(directory) != nullptr, "test temporary filesystem could not be created");
    fixture_directory = directory;
    Require(audio::initialize() == ESP_OK, "actual audio initialize failed");
    TestNaturalEof(); TestPausedFullSeekStop(); TestEofControls();
    TestSlowSdAndFailures(); TestDiagnosticsAndStaleReset();
    TestAlarmAndSupersession(); TestMp3(argv[1]);
    const auto waits = pipeline_host::notification_waits.load(); SleepUs(200000);
    Require(pipeline_host::notification_waits.load() - waits < 60,
            "idle output notifications caused a busy loop");
    audio::stop_playback(); pipeline_host::shutdown = true;
    for (const auto &task : pipeline_host::tasks) task->condition.notify_all();
    for (const auto &task : pipeline_host::tasks) task->thread.join();
    audio::s_pcm->~PcmSession(); heap_caps_free(audio::s_pcm); audio::s_pcm = nullptr;
    heap_caps_free(audio::s_alarm_tone); audio::s_alarm_tone = nullptr;
    pipeline_host::tasks.clear(); pipeline_host::semaphores.clear();
    std::filesystem::remove_all(fixture_directory);
    std::puts("Actual audio.cpp pipeline tests passed; threads joined and temporary audio files removed");
}
