#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>

#include "esp_err.h"

namespace dormhub::storage {

struct ReaderEntry {
    char name[96];
    uint32_t size;
    bool markdown;
};

struct AudioEntry {
    char name[256];
    uint32_t size;
    bool mp3;
};

esp_err_t initialize();
bool flash_ready();
bool sd_ready();
esp_err_t sync_model_files();
esp_err_t create_backup(const std::tm& local_time);
esp_err_t restore_latest_backup();
esp_err_t export_json(char** output);
void free_json(char* output);
esp_err_t import_json(const char* json, size_t length);
esp_err_t append_environment(time_t timestamp, int32_t temperature_centi_c,
                             uint32_t humidity_centi_percent, int32_t dewpoint_centi_c,
                             const char* comfort);
esp_err_t append_focus(time_t timestamp, uint32_t seconds, uint16_t cycles,
                       const char* subject);
size_t list_reader_files(ReaderEntry* entries, size_t capacity);
size_t list_audio_files(AudioEntry* entries, size_t capacity);
esp_err_t read_page(const char* relative_path, uint32_t offset, char* output,
                    size_t capacity, uint32_t* next_offset, bool* eof);

}  // namespace dormhub::storage
