const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const {spawnSync} = require('node:child_process');

// Compile the production handler with real ESP-IDF cJSON and a recording HTTP
// sink. This checks serialization and bounded allocation, not a JS substitute.
test('audio API streams all 500 entries with bounded memory and propagates failures', t => {
  const root = path.resolve(__dirname, '../..');
  const idf = process.env.IDF_PATH || (process.platform === 'win32' ? 'C:/Espressif/frameworks/esp-idf-v5.5.1' : '');
  const json = path.join(idf, 'components/json/cJSON');
  if (!idf || !fs.existsSync(path.join(json, 'cJSON.c'))) return t.skip('Set IDF_PATH to compile the production cJSON handler');
  const source = fs.readFileSync(path.join(root, 'components/dormhub_web/web.cpp'), 'utf8');
  const start = source.indexOf('esp_err_t audio_list_handler(');
  const end = source.indexOf('esp_err_t audio_status_handler(', start);
  assert.ok(start >= 0 && end > start);
  const capacity = fs.readFileSync(path.join(root, 'components/dormhub_player/include/dormhub/player.hpp'), 'utf8')
    .match(/constexpr uint16_t kLibraryCapacity\s*=\s*[^;]+;/)?.[0];
  assert.ok(capacity);
  const temporaryRoot = path.resolve(os.tmpdir());
  const temporary = fs.mkdtempSync(path.join(temporaryRoot, 'dormhub-audio-api-'));
  t.after(() => {
    assert.equal(path.dirname(temporary), temporaryRoot);
    assert.ok(path.basename(temporary).startsWith('dormhub-audio-api-'));
    fs.rmSync(temporary, {recursive: true, force: true});
  });
  const input = path.join(temporary, 'handler.cpp'), object = path.join(temporary, 'cjson.o'), binary = path.join(temporary, 'handler');
  fs.writeFileSync(input, `
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <string>
#include <vector>
#include <algorithm>
#include "cJSON.h"
#include "dormhub/storage.hpp"
namespace storage = dormhub::storage;
struct Allocation { void* pointer; size_t bytes; };
Allocation allocations[64]{};
size_t live_bytes = 0, peak_bytes = 0, allocation_calls = 0;
int fail_allocation = -1;
extern "C" void __real_free(void*);
extern "C" void __wrap_free(void* pointer) {
    for (auto& entry : allocations) if (entry.pointer == pointer && pointer != nullptr) {
        live_bytes -= entry.bytes; entry = {}; break;
    }
    __real_free(pointer);
}
void* tracked_malloc(size_t bytes) {
    if (fail_allocation >= 0 && allocation_calls++ >= static_cast<size_t>(fail_allocation)) return nullptr;
    void* pointer = std::malloc(bytes);
    if (pointer == nullptr) return nullptr;
    bool recorded = false;
    for (auto& entry : allocations) if (entry.pointer == nullptr) {
        entry = {pointer, bytes}; recorded = true; break;
    }
    assert(recorded);
    live_bytes += bytes; peak_bytes = std::max(peak_bytes, live_bytes);
    return pointer;
}
struct httpd_req_t { std::string body; bool terminated = false; bool allowed = true;
    int error = 0, chunks = 0, fail_chunk = -1; size_t max_chunk = 0; };
constexpr int HTTPD_500_INTERNAL_SERVER_ERROR = 500;
bool library_locked = false;
bool allowed_request(httpd_req_t* request) { return request->allowed; }
esp_err_t reject_unauthorized(httpd_req_t* request) { request->error = 403; return ESP_FAIL; }
esp_err_t httpd_resp_send_err(httpd_req_t* request, int error, const char*) { request->error = error; return ESP_FAIL; }
void httpd_resp_set_type(httpd_req_t*, const char*) {}
esp_err_t httpd_resp_send_chunk(httpd_req_t* request, const char* buffer, size_t length) {
    assert(!library_locked);
    if (request->chunks++ == request->fail_chunk) return ESP_FAIL;
    request->max_chunk = std::max(request->max_chunk, length);
    if (length == 0) request->terminated = true;
    else request->body.append(buffer, length);
    return ESP_OK;
}
namespace player {
${capacity}
struct Status { uint16_t track_count; };
std::vector<storage::AudioEntry> library;
int fail_entry = -1;
uint16_t reported_count = 0;
Status status() { return {reported_count}; }
esp_err_t library_entry(uint16_t index, storage::AudioEntry* output) {
    library_locked = true;
    if (index == fail_entry || index >= library.size()) { library_locked = false; return ESP_ERR_NOT_FOUND; }
    *output = library[index]; library_locked = false; return ESP_OK;
}
}
${source.slice(start, end)}
void reset_allocator(int fail = -1) {
    assert(live_bytes == 0); peak_bytes = 0; allocation_calls = 0; fail_allocation = fail;
}
void prepare_library(uint16_t count) {
    player::library.clear(); player::reported_count = count; player::fail_entry = -1;
    for (uint16_t index = 0; index < count; ++index) {
        std::string name = std::to_string(index) + "_";
        const std::string part = "知识\\\"点\\\\复习\\t\\n🙂";
        while (name.size() + part.size() + 4 < sizeof(storage::AudioEntry::name)) name += part;
        name += index % 2 ? ".mp3" : ".wav";
        if (index == 0) name = std::string(240, '\\x01') + ".wav";
        storage::AudioEntry entry{};
        std::memcpy(entry.name, name.c_str(), name.size() + 1);
        entry.size = UINT32_MAX; entry.mp3 = index % 2 != 0;
        player::library.push_back(entry);
    }
}
void verify_body(const httpd_req_t& request, int count) {
    cJSON_InitHooks(nullptr);
    cJSON* root = cJSON_Parse(request.body.c_str()); assert(root != nullptr);
    assert(cJSON_GetArraySize(root) == count);
    for (int index = 0; index < count; ++index) {
        const cJSON* item = cJSON_GetArrayItem(root, index);
        assert(std::strcmp(cJSON_GetObjectItemCaseSensitive(item, "name")->valuestring, player::library[index].name) == 0);
        assert(cJSON_GetObjectItemCaseSensitive(item, "index")->valueint == index);
        assert(cJSON_GetObjectItemCaseSensitive(item, "size")->valuedouble == UINT32_MAX);
        assert(std::strcmp(cJSON_GetObjectItemCaseSensitive(item, "format")->valuestring, index % 2 ? "MP3" : "WAV") == 0);
    }
    cJSON_Delete(root);
    cJSON_Hooks hooks{tracked_malloc, std::free}; cJSON_InitHooks(&hooks);
}
int main() {
    assert(player::kLibraryCapacity == 500);
    cJSON_Hooks hooks{tracked_malloc, std::free}; cJSON_InitHooks(&hooks);
    prepare_library(0); reset_allocator(); httpd_req_t empty;
    assert(audio_list_handler(&empty) == ESP_OK && empty.terminated && empty.body == "[]");
    prepare_library(1); reset_allocator(); httpd_req_t one;
    assert(audio_list_handler(&one) == ESP_OK && one.terminated && live_bytes == 0);
    const size_t single_peak = peak_bytes; verify_body(one, 1);
    prepare_library(500); reset_allocator(); httpd_req_t full;
    assert(audio_list_handler(&full) == ESP_OK && full.terminated && live_bytes == 0);
    const size_t full_peak = peak_bytes;
    assert(full.max_chunk <= 2048 && full.chunks > 1 && full_peak <= single_peak + 64);
    verify_body(full, 500);
    std::printf("500 entries: bytes=%zu chunks=%d heap_peak=%zu single_peak=%zu\\n", full.body.size(), full.chunks, full_peak, single_peak);
    player::reported_count = 501; reset_allocator(); httpd_req_t oversized;
    assert(audio_list_handler(&oversized) == ESP_OK); verify_body(oversized, 500);
    reset_allocator(); httpd_req_t denied; denied.allowed = false;
    assert(audio_list_handler(&denied) != ESP_OK && denied.error == 403 && denied.chunks == 0);
    reset_allocator(0); httpd_req_t no_memory;
    assert(audio_list_handler(&no_memory) != ESP_OK && no_memory.error == 500 && live_bytes == 0);
    reset_allocator(600); httpd_req_t partial_memory;
    assert(audio_list_handler(&partial_memory) == ESP_ERR_NO_MEM && !partial_memory.terminated && partial_memory.chunks > 0 && live_bytes == 0);
    reset_allocator(); httpd_req_t socket_failure; socket_failure.fail_chunk = 2;
    assert(audio_list_handler(&socket_failure) != ESP_OK && !socket_failure.terminated && live_bytes == 0);
    reset_allocator(); player::fail_entry = 300; httpd_req_t changed;
    assert(audio_list_handler(&changed) == ESP_ERR_NOT_FOUND && !changed.terminated && live_bytes == 0);
    std::puts("Audio API escaping, capacity, allocation and failure tests passed");
}
`, 'utf8');
  const hostPath = filename => process.platform === 'win32' ? filename.replace(/^([A-Za-z]):/, (_, drive) => `/mnt/${drive.toLowerCase()}`).replaceAll('\\', '/') : filename;
  function run(command, args) {
    const result = process.platform === 'win32' ? spawnSync('wsl.exe', ['-d', process.env.DORMHUB_WSL_DISTRO || 'resolute', '--exec', command, ...args], {encoding: 'utf8'}) :
      spawnSync(command, args, {encoding: 'utf8'});
    assert.equal(result.status, 0, result.error?.message || `${result.stdout}\n${result.stderr}`);
    return result.stdout;
  }
  run('cc', ['-std=c11', '-Wall', '-Wextra', '-Werror', `-I${hostPath(json)}`, '-c', hostPath(path.join(json, 'cJSON.c')), '-o', hostPath(object)]);
  run('c++', ['-std=c++17', '-Wall', '-Wextra', '-Werror', `-I${hostPath(json)}`,
    `-I${hostPath(path.join(root, 'tests/runtime/stubs'))}`, `-I${hostPath(path.join(root, 'components/dormhub_storage/include'))}`,
    hostPath(input), hostPath(object), '-Wl,--wrap=free', '-o', hostPath(binary)]);
  const output = run(hostPath(binary), []);
  assert.match(output, /500 entries: bytes=\d+ chunks=\d+ heap_peak=\d+/);
  assert.match(output, /Audio API escaping, capacity, allocation and failure tests passed/);
  t.diagnostic(output.trim());
});
