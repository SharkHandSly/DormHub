#include "dormhub/web.hpp"
#include "dormhub/management.hpp"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <netinet/in.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>

#include "cJSON.h"
#include "dormhub/board.hpp"
#include "dormhub/academic.hpp"
#include "dormhub/audio.hpp"
#include "dormhub/player.hpp"
#include "dormhub/daily.hpp"
#include "dormhub/event.hpp"
#include "dormhub/event_bus.hpp"
#include "dormhub/model.hpp"
#include "dormhub/storage.hpp"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

extern const uint8_t web_index_start[] asm("_binary_index_html_gz_start");
extern const uint8_t web_index_end[] asm("_binary_index_html_gz_end");

namespace dormhub::web {
namespace {

constexpr char kTag[] = "web";
constexpr size_t kMaxImportBytes = 64 * 1024;
constexpr size_t kMaxPlaybackName = audio::kPlaybackNameCapacity;
httpd_handle_t s_server;
char s_ssid[33]{};
bool s_running;
std::atomic_bool s_station_connected{false};
const char* player_error(esp_err_t error) {
    switch (error) {
        case ESP_OK: return "";
        case ESP_ERR_NOT_FOUND: return "SD 卡或音频文件不可用，请检查后刷新曲库";
        case ESP_ERR_INVALID_STATE: return "音频设备不可用或播放被闹钟、录音中断";
        case ESP_ERR_NOT_SUPPORTED: return "音频格式无法解码，请使用 MP3 或 16 位 PCM WAV";
        case ESP_ERR_INVALID_RESPONSE: return "音频文件为空、损坏或不完整";
        case ESP_ERR_TIMEOUT: return "音频或 SD 卡响应超时";
        case ESP_ERR_NO_MEM: return "播放器内存不足";
        case ESP_ERR_INVALID_ARG: return "曲目或播放参数无效";
        default: return "音频读取、输出或设置保存失败";
    }
}

esp_err_t player_action_response(httpd_req_t* request, esp_err_t result) {
    if (result != ESP_OK) {
        httpd_resp_set_status(request, result == ESP_ERR_INVALID_ARG ? "400 Bad Request"
                                                                   : "409 Conflict");
        return httpd_resp_sendstr(request, player_error(result));
    }
    httpd_resp_set_type(request, "application/json");
    return httpd_resp_sendstr(request, "{\"accepted\":true}");
}

void wifi_event(void*, esp_event_base_t base, int32_t id, void*) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_station_connected = false;
        (void)esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_station_connected = true;
    }
}

// 192.168.4.1, the address esp_netif_create_default_wifi_ap() assigns.
constexpr uint32_t kSoftApAddress = 0xC0A80401UL;

// With CONFIG_LWIP_IPV6 enabled (the ESP-IDF default) esp_http_server listens
// on a PF_INET6 socket, so a request from an IPv4 client reaches us as the
// v4-mapped ::ffff:192.168.4.1 and an AF_INET-only comparison rejects it.
// That turned every management request into "403/401" and made the page
// unreachable; both families have to be accepted here.
bool address_is_softap(const sockaddr* address) {
    if (address->sa_family == AF_INET) {
        const auto* v4 = reinterpret_cast<const sockaddr_in*>(address);
        return ntohl(v4->sin_addr.s_addr) == kSoftApAddress;
    }
    if (address->sa_family == AF_INET6) {
        const auto* v6 = reinterpret_cast<const sockaddr_in6*>(address);
        if (!IN6_IS_ADDR_V4MAPPED(&v6->sin6_addr)) return false;
        const uint8_t* octets = v6->sin6_addr.s6_addr + 12;
        return octets[0] == 192 && octets[1] == 168 && octets[2] == 4 &&
               octets[3] == 1;
    }
    return false;
}

bool request_from_softap(httpd_req_t* request) {
    sockaddr_storage local{};
    socklen_t length = sizeof(local);
    const int descriptor = httpd_req_to_sockfd(request);
    if (descriptor < 0 ||
        getsockname(descriptor, reinterpret_cast<sockaddr*>(&local), &length) != 0) {
        return false;
    }
    return address_is_softap(reinterpret_cast<const sockaddr*>(&local));
}

bool allowed_request(httpd_req_t* request) {
    if (!request_from_softap(request)) return false;
    // With passwordless local management, a page on another site must not be
    // able to submit changes through the browser of a connected hotspot user.
    if (request->method != HTTP_POST) return true;
    const size_t length = httpd_req_get_hdr_value_len(request, "Origin");
    if (length == 0) return true;  // non-browser clients
    char origin[64]{};
    if (length >= sizeof(origin) || httpd_req_get_hdr_value_str(request, "Origin", origin,
                                                               sizeof(origin)) != ESP_OK) return false;
    return std::strcmp(origin, "http://192.168.4.1") == 0 ||
           std::strcmp(origin, "http://192.168.4.1:80") == 0;
}

esp_err_t reject_unauthorized(httpd_req_t* request) {
    httpd_resp_set_status(request, "403 Forbidden");
    return httpd_resp_sendstr(request, "请连接设备热点并从管理页面操作");
}

esp_err_t index_handler(httpd_req_t* request) {
    if (!request_from_softap(request)) {
        httpd_resp_set_status(request, "403 Forbidden");
        return httpd_resp_sendstr(request, "管理页面仅允许从设备热点访问");
    }
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    httpd_resp_set_hdr(request, "Content-Encoding", "gzip");
    return httpd_resp_send(request, reinterpret_cast<const char*>(web_index_start),
                           web_index_end - web_index_start);
}

esp_err_t state_handler(httpd_req_t* request) {
    if (!allowed_request(request)) return reject_unauthorized(request);
    char* json = nullptr;
    const esp_err_t result = storage::export_json(&json);
    if (result != ESP_OK) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                                     esp_err_to_name(result));
    httpd_resp_set_type(request, "application/json");
    const esp_err_t send_result = httpd_resp_sendstr(request, json);
    storage::free_json(json);
    return send_result;
}

esp_err_t audio_list_handler(httpd_req_t* request) {
    if (!allowed_request(request)) return reject_unauthorized(request);
    const size_t reported_count = player::status().track_count;
    const size_t count = reported_count < player::kLibraryCapacity ? reported_count
                                                                 : player::kLibraryCapacity;
    // Keep HTTP memory bounded by one entry and one chunk, even for a full
    // library. library_entry() releases the player lock before network writes.
    char chunk[2048];
    size_t used = 1;
    chunk[0] = '[';
    bool sent = false, first = true;
    httpd_resp_set_type(request, "application/json");
    const auto flush = [&]() {
        const esp_err_t result = httpd_resp_send_chunk(request, chunk, used);
        if (result == ESP_OK) { used = 0; sent = true; }
        return result;
    };
    const auto out_of_memory = [&]() {
        return sent ? ESP_ERR_NO_MEM : httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                                          "内存不足");
    };
    for (size_t index = 0; index < count; ++index) {
        storage::AudioEntry entry{};
        const esp_err_t entry_result = player::library_entry(static_cast<uint16_t>(index), &entry);
        if (entry_result != ESP_OK) {
            return sent ? entry_result : httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                                             "曲库已变化，请重试");
        }
        cJSON* item = cJSON_CreateObject();
        if (item == nullptr) return out_of_memory();
        const bool complete = cJSON_AddStringToObject(item, "name", entry.name) != nullptr &&
            cJSON_AddNumberToObject(item, "size", entry.size) != nullptr &&
            cJSON_AddStringToObject(item, "format", entry.mp3 ? "MP3" : "WAV") != nullptr &&
            cJSON_AddNumberToObject(item, "index", index) != nullptr;
        char* json = complete ? cJSON_PrintUnformatted(item) : nullptr;
        cJSON_Delete(item);
        if (json == nullptr) return out_of_memory();
        const size_t length = std::strlen(json);
        if (length + 2 > sizeof(chunk)) { std::free(json); return ESP_ERR_INVALID_SIZE; }
        if (used + length + (first ? 0 : 1) + 1 > sizeof(chunk)) {
            const esp_err_t result = flush();
            if (result != ESP_OK) { std::free(json); return result; }
        }
        if (!first) chunk[used++] = ',';
        std::memcpy(chunk + used, json, length);
        used += length;
        first = false;
        std::free(json);
    }
    chunk[used++] = ']';
    const esp_err_t result = flush();
    return result == ESP_OK ? httpd_resp_send_chunk(request, nullptr, 0) : result;
}

esp_err_t audio_status_handler(httpd_req_t* request) {
    if (!allowed_request(request)) return reject_unauthorized(request);
    const player::Status service = player::status();
    const audio::PlaybackStatus& status = service.playback;
    const char* state = status.state == audio::PlaybackState::kPlaying ? "playing"
                        : status.state == audio::PlaybackState::kPaused ? "paused"
                                                                       : "idle";
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "内存不足");
    cJSON_AddStringToObject(root, "state", state);
    cJSON_AddStringToObject(root, "file", status.name);
    cJSON_AddNumberToObject(root, "elapsed", status.elapsed_seconds);
    cJSON_AddNumberToObject(root, "total", status.total_seconds);
    uint8_t saved_volume = status.volume_percent;
    bool muted = false;
    Model& model = Model::instance();
    if (model.lock() == ESP_OK) {
        saved_volume = model.state().settings.volume_percent;
        muted = model.state().settings.muted != 0;
        model.unlock();
    }
    cJSON_AddNumberToObject(root, "volume", saved_volume);
    cJSON_AddBoolToObject(root, "muted", muted);
    cJSON_AddNumberToObject(root, "effective_volume", status.volume_percent);
    cJSON_AddBoolToObject(root, "supported", audio::available());
    cJSON_AddBoolToObject(root, "loading", service.loading);
    cJSON_AddBoolToObject(root, "sd_online", service.sd_online);
    cJSON_AddNumberToObject(root, "mode", static_cast<uint8_t>(service.mode));
    cJSON_AddStringToObject(root, "mode_name", player::mode_name(service.mode));
    cJSON_AddNumberToObject(root, "track_count", service.track_count);
    const int index = service.current_index == player::kNoTrack ? -1 : service.current_index;
    cJSON_AddNumberToObject(root, "current_index", index);
    cJSON_AddNumberToObject(root, "track_index", index);
    cJSON_AddStringToObject(root, "error", player_error(service.last_error));
    cJSON_AddNumberToObject(root, "error_code", service.last_error);
    char* json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == nullptr) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "内存不足");
    httpd_resp_set_type(request, "application/json");
    const esp_err_t result = httpd_resp_sendstr(request, json);
    std::free(json);
    return result;
}

esp_err_t daily_handler(httpd_req_t* request) {
    if (!allowed_request(request)) return reject_unauthorized(request);
    char* json = nullptr;
    const esp_err_t result = daily::export_json(&json);
    if (result != ESP_OK) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                                     esp_err_to_name(result));
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    const esp_err_t send_result = httpd_resp_sendstr(request, json);
    daily::free_json(json);
    return send_result;
}

esp_err_t receive_body(httpd_req_t* request, char* buffer, size_t capacity, size_t* length) {
    if (request->content_len <= 0 || static_cast<size_t>(request->content_len) >= capacity) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t received = 0;
    while (received < static_cast<size_t>(request->content_len)) {
        const int result = httpd_req_recv(request, buffer + received,
                                          request->content_len - received);
        if (result <= 0) return ESP_FAIL;
        received += result;
    }
    buffer[received] = '\0';
    *length = received;
    return ESP_OK;
}

esp_err_t manage_handler(httpd_req_t* request) {
    if (!allowed_request(request)) return reject_unauthorized(request);
    char* buffer = static_cast<char*>(std::malloc(kMaxImportBytes));
    if (buffer == nullptr) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "内存不足");
    size_t length = 0;
    char message[128]{};
    esp_err_t result = receive_body(request, buffer, kMaxImportBytes, &length);
    if (result == ESP_OK) result = apply_management_json(buffer, length, message, sizeof(message));
    else std::snprintf(message, sizeof(message), "请求过大或连接中断");
    std::free(buffer);
    if (result != ESP_OK) {
        if (result == ESP_ERR_INVALID_STATE) {
            httpd_resp_set_status(request, "409 Conflict");
            return httpd_resp_sendstr(request, message);
        }
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, message);
    }
    (void)storage::sync_model_files();
    Event event{};
    event.type = EventType::kStorageChanged;
    event.source = EventSource::kStorage;
    event.timestamp_us = esp_timer_get_time();
    (void)EventBus::instance().publish(event, 0);
    httpd_resp_set_type(request, "application/json");
    return httpd_resp_sendstr(request, "{\"ok\":true}");
}

cJSON* occurrence_json(const academic::CourseOccurrence& item, time_t now) {
    cJSON* value = cJSON_CreateObject();
    if (value == nullptr) return nullptr;
    cJSON_AddNumberToObject(value, "id", item.course.id);
    cJSON_AddStringToObject(value, "name", item.course.name);
    cJSON_AddStringToObject(value, "room", item.course.room);
    cJSON_AddStringToObject(value, "teacher", item.course.teacher);
    cJSON_AddNumberToObject(value, "start_minute", item.course.start_minute);
    cJSON_AddNumberToObject(value, "end_minute", item.course.end_minute);
    cJSON_AddNumberToObject(value, "start", item.start_epoch);
    cJSON_AddNumberToObject(value, "end", item.end_epoch);
    cJSON_AddBoolToObject(value, "current", item.start_epoch <= now && now < item.end_epoch);
    cJSON_AddBoolToObject(value, "changed", item.temporary_change);
    return value;
}

esp_err_t timetable_handler(httpd_req_t* request) {
    if (!allowed_request(request)) return reject_unauthorized(request);
    time_t now = 0;
    time(&now);
    std::tm local{};
    localtime_r(&now, &local);
    local.tm_hour = 0; local.tm_min = 0; local.tm_sec = 0; local.tm_isdst = 0;
    char query[64]{};
    char requested[16]{};
    if (httpd_req_get_url_query_len(request) > 0) {
        if (httpd_req_get_url_query_str(request, query, sizeof(query)) != ESP_OK ||
            httpd_query_key_value(query, "date", requested, sizeof(requested)) != ESP_OK)
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "日期无效");
        int year = 0, month = 0, day = 0;
        char extra = 0;
        if (std::sscanf(requested, "%4d-%2d-%2d%c", &year, &month, &day, &extra) != 3 ||
            year < 2020 || year > 2100 || month < 1 || month > 12 || day < 1 || day > 31)
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "日期无效");
        local.tm_year = year - 1900; local.tm_mon = month - 1; local.tm_mday = day;
    }
    const time_t date = mktime(&local);
    char actual[16]{};
    strftime(actual, sizeof(actual), "%Y-%m-%d", &local);
    if (requested[0] && std::strcmp(actual, requested) != 0)
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "日期无效");
    auto* entries = static_cast<academic::CourseOccurrence*>(
        std::malloc(sizeof(academic::CourseOccurrence) * academic::kMaxDayCourses));
    if (entries == nullptr) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "内存不足");
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) { std::free(entries); return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "内存不足"); }
    cJSON_AddStringToObject(root, "date", actual);
    Model& model = Model::instance();
    if (model.lock() != ESP_OK) {
        std::free(entries); cJSON_Delete(root);
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "设备忙");
    }
    cJSON_AddNumberToObject(root, "week", model.semester_week(date));
    cJSON* courses = cJSON_AddArrayToObject(root, "courses");
    const size_t count = academic::day_courses(model.state(), date, entries, academic::kMaxDayCourses);
    bool current = false;
    for (size_t i = 0; i < count; ++i) {
        cJSON_AddItemToArray(courses, occurrence_json(entries[i], now));
        if (!current && entries[i].start_epoch <= now && now < entries[i].end_epoch) {
            cJSON_AddItemToObject(root, "current", occurrence_json(entries[i], now));
            current = true;
        }
    }
    if (!current) cJSON_AddNullToObject(root, "current");
    cJSON* tomorrow = cJSON_AddArrayToObject(root, "tomorrow");
    const size_t tomorrow_count = academic::day_courses(model.state(), date + 86400, entries, academic::kMaxDayCourses);
    for (size_t i = 0; i < tomorrow_count; ++i) cJSON_AddItemToArray(tomorrow, occurrence_json(entries[i], now));
    model.unlock();
    std::free(entries);
    char* json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == nullptr) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "内存不足");
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    const esp_err_t result = httpd_resp_sendstr(request, json);
    cJSON_free(json);
    return result;
}

esp_err_t import_handler(httpd_req_t* request) {
    if (!allowed_request(request)) return reject_unauthorized(request);
    char* buffer = static_cast<char*>(std::malloc(kMaxImportBytes));
    if (buffer == nullptr) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "内存不足");
    size_t length = 0;
    esp_err_t result = receive_body(request, buffer, kMaxImportBytes, &length);
    if (result == ESP_OK) result = storage::import_json(buffer, length);
    std::free(buffer);
    if (result != ESP_OK) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                                     esp_err_to_name(result));
    (void)storage::sync_model_files();
    Event event{};
    event.type = EventType::kStorageChanged;
    event.source = EventSource::kStorage;
    event.timestamp_us = esp_timer_get_time();
    (void)EventBus::instance().publish(event, 0);
    return httpd_resp_sendstr(request, "{\"ok\":true}");
}

esp_err_t action_handler(httpd_req_t* request) {
    if (!allowed_request(request)) return reject_unauthorized(request);
    char buffer[512]{};
    size_t length = 0;
    const esp_err_t receive_result = receive_body(request, buffer, sizeof(buffer), &length);
    if (receive_result != ESP_OK) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "请求过大");
    cJSON* root = cJSON_ParseWithLength(buffer, length);
    const cJSON* action = root == nullptr ? nullptr : cJSON_GetObjectItemCaseSensitive(root, "action");
    if (!cJSON_IsString(action)) {
        cJSON_Delete(root);
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "缺少 action");
    }
    if (std::strcmp(action->valuestring, "audio_stop") == 0) {
        player::stop();
        cJSON_Delete(root);
        return player_action_response(request, ESP_OK);
    }
    esp_err_t player_result = ESP_OK;
    bool player_action = true;
    if (std::strcmp(action->valuestring, "audio_pause") == 0) player_result = player::pause();
    else if (std::strcmp(action->valuestring, "audio_resume") == 0) player_result = player::resume();
    else if (std::strcmp(action->valuestring, "audio_toggle") == 0) player_result = player::toggle();
    else if (std::strcmp(action->valuestring, "audio_next") == 0) player_result = player::next();
    else if (std::strcmp(action->valuestring, "audio_previous") == 0) player_result = player::previous();
    else if (std::strcmp(action->valuestring, "audio_refresh") == 0) player_result = player::refresh_library();
    else if (std::strcmp(action->valuestring, "audio_seek") == 0) {
        const cJSON* seconds = cJSON_GetObjectItemCaseSensitive(root, "seconds");
        if (!cJSON_IsNumber(seconds) || !std::isfinite(seconds->valuedouble) ||
            std::floor(seconds->valuedouble) != seconds->valuedouble ||
            seconds->valuedouble < 0 || seconds->valuedouble > 24 * 3600)
            player_result = ESP_ERR_INVALID_ARG;
        else player_result = player::seek(static_cast<uint32_t>(seconds->valuedouble));
    } else if (std::strcmp(action->valuestring, "audio_play") == 0) {
        const cJSON* file = cJSON_GetObjectItemCaseSensitive(root, "file");
        if (!cJSON_IsString(file) || file->valuestring == nullptr ||
            std::strlen(file->valuestring) >= kMaxPlaybackName) player_result = ESP_ERR_INVALID_ARG;
        else player_result = player::play(file->valuestring);
    } else if (std::strcmp(action->valuestring, "audio_mode") == 0) {
        const cJSON* mode = cJSON_GetObjectItemCaseSensitive(root, "mode");
        if (!cJSON_IsNumber(mode) || !std::isfinite(mode->valuedouble) ||
            std::floor(mode->valuedouble) != mode->valuedouble ||
            mode->valuedouble < 0 || mode->valuedouble > 3) player_result = ESP_ERR_INVALID_ARG;
        else player_result = player::set_mode(static_cast<player::Mode>(static_cast<uint8_t>(mode->valuedouble)));
    } else if (std::strcmp(action->valuestring, "audio_volume") == 0 ||
               std::strcmp(action->valuestring, "audio_mute") == 0) {
        const bool mute_action = std::strcmp(action->valuestring, "audio_mute") == 0;
        const cJSON* volume = cJSON_GetObjectItemCaseSensitive(root, "volume");
        const cJSON* muted = cJSON_GetObjectItemCaseSensitive(root, "muted");
        if (mute_action ? !cJSON_IsBool(muted)
                        : (!cJSON_IsNumber(volume) || !std::isfinite(volume->valuedouble) ||
            std::floor(volume->valuedouble) != volume->valuedouble ||
            volume->valuedouble < 0 || volume->valuedouble > 100)) player_result = ESP_ERR_INVALID_ARG;
        else {
            Model& model = Model::instance();
            player_result = model.lock();
            if (player_result == ESP_OK) {
                // Model uses a recursive mutex. Keep the read/modify/save in
                // one lock so a simultaneous device volume or mute change
                // cannot be replaced by a stale settings snapshot.
                auto settings = model.state().settings;
                if (mute_action) settings.muted = cJSON_IsTrue(muted);
                else {
                    settings.volume_percent = static_cast<uint8_t>(volume->valuedouble);
                    settings.muted = 0;
                }
                player_result = model.set_settings(settings);
                model.unlock();
                if (player_result == ESP_OK) {
                    player_result = audio::apply_settings();
                    (void)storage::sync_model_files();
                    Event event{};
                    event.type = EventType::kStorageChanged;
                    event.source = EventSource::kStorage;
                    event.timestamp_us = esp_timer_get_time();
                    (void)EventBus::instance().publish(event, 0);
                }
            }
        }
    } else player_action = false;
    if (player_action) {
        cJSON_Delete(root);
        return player_action_response(request, player_result);
    }
    uint32_t command = 0;
    if (std::strcmp(action->valuestring, "task_toggle") == 0) command = 1;
    else if (std::strcmp(action->valuestring, "alarm_quick") == 0) command = 2;
    else if (std::strcmp(action->valuestring, "focus_toggle") == 0) command = 3;
    else if (std::strcmp(action->valuestring, "focus_25") == 0) command = 4;
    else if (std::strcmp(action->valuestring, "focus_50") == 0) command = 5;
    else if (std::strcmp(action->valuestring, "focus_stop") == 0) command = 6;
    else if (std::strcmp(action->valuestring, "backup") == 0) command = 7;
    else if (std::strcmp(action->valuestring, "set_time") == 0) command = 8;
    else if (std::strcmp(action->valuestring, "refresh_daily") == 0) command = 10;
    if (command == 0) { cJSON_Delete(root); return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "未知操作"); }
    Event event{};
    event.type = EventType::kWebCommand;
    event.source = EventSource::kUi;
    event.flags = command;
    if (command == 8) {
        const cJSON* epoch = cJSON_GetObjectItemCaseSensitive(root, "epoch");
        if (!cJSON_IsNumber(epoch)) { cJSON_Delete(root); return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "时间无效"); }
        event.value_u32 = static_cast<uint32_t>(epoch->valuedouble);
    }
    event.timestamp_us = esp_timer_get_time();
    cJSON_Delete(root);
    const esp_err_t result = EventBus::instance().publish(event, pdMS_TO_TICKS(100));
    if (result != ESP_OK) {
        httpd_resp_set_status(request, "503 Service Unavailable");
        return httpd_resp_sendstr(request, "设备忙");
    }
    return httpd_resp_sendstr(request, "{\"accepted\":true}");
}

esp_err_t start_http() {
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 10 * 1024;
    config.max_uri_handlers = 10;
    ESP_RETURN_ON_ERROR(httpd_start(&s_server, &config), kTag, "HTTP server failed");
    const httpd_uri_t routes[]{
        {.uri = "/", .method = HTTP_GET, .handler = index_handler, .user_ctx = nullptr},
        {.uri = "/api/state", .method = HTTP_GET, .handler = state_handler, .user_ctx = nullptr},
        {.uri = "/api/export", .method = HTTP_GET, .handler = state_handler, .user_ctx = nullptr},
        {.uri = "/api/audio", .method = HTTP_GET, .handler = audio_list_handler, .user_ctx = nullptr},
        {.uri = "/api/audio/status", .method = HTTP_GET, .handler = audio_status_handler, .user_ctx = nullptr},
        {.uri = "/api/daily", .method = HTTP_GET, .handler = daily_handler, .user_ctx = nullptr},
        {.uri = "/api/timetable", .method = HTTP_GET, .handler = timetable_handler, .user_ctx = nullptr},
        {.uri = "/api/manage", .method = HTTP_POST, .handler = manage_handler, .user_ctx = nullptr},
        {.uri = "/api/import", .method = HTTP_POST, .handler = import_handler, .user_ctx = nullptr},
        {.uri = "/api/action", .method = HTTP_POST, .handler = action_handler, .user_ctx = nullptr},
    };
    for (const auto& route : routes) {
        ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_server, &route), kTag,
                            "HTTP route registration failed");
    }
    return ESP_OK;
}

}  // namespace

esp_err_t ensure_management_password() {
    Model& model = Model::instance();
    if (model.lock() != ESP_OK) return ESP_ERR_TIMEOUT;
    DeviceSettings settings = model.state().settings;
    model.unlock();
    if (std::strcmp(settings.web_password, "dormhub42") != 0 &&
        std::strlen(settings.web_password) >= 12) return ESP_OK;

    uint8_t mac[6]{};
    ESP_RETURN_ON_ERROR(esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP), kTag, "MAC read failed");
    std::snprintf(settings.web_password, sizeof(settings.web_password),
                  "DH-%02X%02X-%08lX-%08lX", mac[4], mac[5],
                  static_cast<unsigned long>(esp_random()),
                  static_cast<unsigned long>(esp_random()));
    ESP_RETURN_ON_ERROR(model.set_settings(settings), kTag,
                        "initial management password save failed");
    ESP_LOGI(kTag, "Generated a unique hotspot password and SD update signing key");
    return ESP_OK;
}

esp_err_t initialize() {
    ESP_RETURN_ON_ERROR(ensure_management_password(), kTag,
                        "management password initialization failed");
    Model& model = Model::instance();
    if (model.lock() != ESP_OK) return ESP_ERR_TIMEOUT;
    const bool enabled = model.state().settings.softap_enabled != 0;
    char password[65]{};
    char station_ssid[33]{};
    char station_password[65]{};
    std::snprintf(password, sizeof(password), "%s", model.state().settings.web_password);
    strlcpy(station_ssid, model.state().settings.wifi_ssid, sizeof(station_ssid));
    strlcpy(station_password, model.state().settings.wifi_password, sizeof(station_password));
    model.unlock();
    if (!enabled) return ESP_OK;

    uint8_t mac[6]{};
    ESP_RETURN_ON_ERROR(esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP), kTag, "MAC read failed");
    esp_err_t result = esp_netif_init();
    if (result != ESP_OK && result != ESP_ERR_INVALID_STATE) return result;
    result = esp_event_loop_create_default();
    if (result != ESP_OK && result != ESP_ERR_INVALID_STATE) return result;
    if (esp_netif_create_default_wifi_ap() == nullptr) return ESP_ERR_NO_MEM;
    if (station_ssid[0] != '\0' && esp_netif_create_default_wifi_sta() == nullptr)
        return ESP_ERR_NO_MEM;
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init), kTag, "Wi-Fi init failed");
    std::snprintf(s_ssid, sizeof(s_ssid), "DormHub-%02X%02X", mac[4], mac[5]);
    wifi_config_t config{};
    strlcpy(reinterpret_cast<char*>(config.ap.ssid), s_ssid, sizeof(config.ap.ssid));
    strlcpy(reinterpret_cast<char*>(config.ap.password), password, sizeof(config.ap.password));
    config.ap.ssid_len = std::strlen(s_ssid);
    config.ap.channel = 1;
    config.ap.max_connection = 2;
    config.ap.authmode = WIFI_AUTH_WPA2_WPA3_PSK;
    config.ap.pmf_cfg.capable = true;
    config.ap.pmf_cfg.required = true;
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(station_ssid[0] == '\0' ? WIFI_MODE_AP : WIFI_MODE_APSTA),
                        kTag, "Wi-Fi mode failed");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &config), kTag, "SoftAP config failed");
    if (station_ssid[0] != '\0') {
        wifi_config_t station{};
        strlcpy(reinterpret_cast<char*>(station.sta.ssid), station_ssid,
                sizeof(station.sta.ssid));
        strlcpy(reinterpret_cast<char*>(station.sta.password), station_password,
                sizeof(station.sta.password));
        station.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
        ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &station), kTag,
                            "station config failed");
        ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
                                                       wifi_event, nullptr), kTag,
                            "station event failed");
        ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                       wifi_event, nullptr), kTag,
                            "IP event failed");
    }
    ESP_RETURN_ON_ERROR(esp_wifi_start(), kTag, "SoftAP start failed");
    if (station_ssid[0] != '\0') (void)esp_wifi_connect();
    ESP_RETURN_ON_ERROR(start_http(), kTag, "Web server start failed");
    s_running = true;
    ESP_LOGI(kTag, "SoftAP %s ready at http://192.168.4.1", s_ssid);
    return ESP_OK;
}

bool running() { return s_running; }
bool station_connected() { return s_station_connected; }
const char* access_point_ssid() { return s_ssid; }
const char* address() { return "192.168.4.1"; }

}  // namespace dormhub::web
