#include "dormhub/ota.hpp"

#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

#include "dormhub/board.hpp"
#include "dormhub/model.hpp"
#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "mbedtls/md.h"

namespace dormhub::ota {
namespace {
constexpr char kTag[] = "ota";
constexpr char kUpdatePath[] = "/sdcard/update.bin";
constexpr char kSignaturePath[] = "/sdcard/update.hmac";
constexpr char kAppliedPath[] = "/sdcard/update.applied.bin";
constexpr char kAppliedSignaturePath[] = "/sdcard/update.applied.hmac";

bool decode_signature(std::array<uint8_t, 32>& signature) {
    FILE* file = std::fopen(kSignaturePath, "rb");
    if (file == nullptr) return false;
    char encoded[65]{};
    const size_t length = std::fread(encoded, 1, 64, file);
    std::fclose(file);
    if (length != 64) return false;
    auto nibble = [](char value) -> int {
        if (value >= '0' && value <= '9') return value - '0';
        value = static_cast<char>(std::tolower(static_cast<unsigned char>(value)));
        return value >= 'a' && value <= 'f' ? value - 'a' + 10 : -1;
    };
    for (size_t i = 0; i < signature.size(); ++i) {
        const int high = nibble(encoded[i * 2]);
        const int low = nibble(encoded[i * 2 + 1]);
        if (high < 0 || low < 0) return false;
        signature[i] = static_cast<uint8_t>((high << 4) | low);
    }
    return true;
}

bool constant_time_equal(const uint8_t* left, const uint8_t* right, size_t length) {
    uint8_t difference = 0;
    for (size_t i = 0; i < length; ++i) difference |= left[i] ^ right[i];
    return difference == 0;
}

bool newer_version(const char* candidate, const char* running) {
    unsigned candidate_parts[3]{};
    unsigned running_parts[3]{};
    if (std::sscanf(candidate, "%u.%u.%u", &candidate_parts[0], &candidate_parts[1],
                    &candidate_parts[2]) != 3 ||
        std::sscanf(running, "%u.%u.%u", &running_parts[0], &running_parts[1],
                    &running_parts[2]) != 3) return false;
    for (size_t i = 0; i < 3; ++i) {
        if (candidate_parts[i] != running_parts[i]) {
            return candidate_parts[i] > running_parts[i];
        }
    }
    return false;
}

esp_err_t verify_update_hmac(FILE* file, uint8_t* buffer, size_t buffer_size) {
    if (buffer == nullptr || buffer_size == 0) return ESP_ERR_INVALID_ARG;
    std::array<uint8_t, 32> expected{};
    if (!decode_signature(expected)) return ESP_ERR_INVALID_CRC;
    char password[sizeof(DeviceSettings::web_password)]{};
    Model& model = Model::instance();
    ESP_RETURN_ON_ERROR(model.lock(), kTag, "model lock failed");
    strlcpy(password, model.state().settings.web_password, sizeof(password));
    model.unlock();

    mbedtls_md_context_t context;
    mbedtls_md_init(&context);
    const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    int result = info == nullptr ? -1 : mbedtls_md_setup(&context, info, 1);
    if (result == 0) {
        result = mbedtls_md_hmac_starts(&context,
                 reinterpret_cast<const unsigned char*>(password), std::strlen(password));
    }
    while (result == 0) {
        const size_t read = std::fread(buffer, 1, buffer_size, file);
        if (read > 0) result = mbedtls_md_hmac_update(&context, buffer, read);
        if (read < buffer_size) {
            if (std::ferror(file) != 0) result = -1;
            break;
        }
    }
    std::array<uint8_t, 32> actual{};
    if (result == 0) result = mbedtls_md_hmac_finish(&context, actual.data());
    mbedtls_md_free(&context);
    std::memset(password, 0, sizeof(password));
    if (std::fseek(file, 0, SEEK_SET) != 0) return ESP_FAIL;
    return result == 0 && constant_time_equal(expected.data(), actual.data(), actual.size())
               ? ESP_OK : ESP_ERR_INVALID_CRC;
}
}

esp_err_t confirm_running_image() {
    const esp_partition_t* running = esp_ota_get_running_partition();
    esp_ota_img_states_t state{};
    const esp_err_t result = esp_ota_get_state_partition(running, &state);
    if (result == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGI(kTag, "firmware self-test passed; confirming OTA image");
        return esp_ota_mark_app_valid_cancel_rollback();
    }
    return result == ESP_ERR_NOT_SUPPORTED ? ESP_OK : result;
}

esp_err_t apply_sd_update_if_present() {
    if (!board::sd_mounted()) return ESP_ERR_NOT_FOUND;
    ESP_RETURN_ON_ERROR(board::sd_lock(3000), kTag, "SD lock failed");
    FILE* file = std::fopen(kUpdatePath, "rb");
    if (file == nullptr) { board::sd_unlock(); return ESP_ERR_NOT_FOUND; }
    auto buffer = std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[4096]);
    if (!buffer) {
        std::fclose(file);
        board::sd_unlock();
        return ESP_ERR_NO_MEM;
    }
    esp_err_t result = verify_update_hmac(file, buffer.get(), 4096);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "SD update authentication failed");
        std::fclose(file);
        board::sd_unlock();
        return result;
    }
    const esp_partition_t* target = esp_ota_get_next_update_partition(nullptr);
    if (target == nullptr) { std::fclose(file); board::sd_unlock(); return ESP_ERR_NOT_FOUND; }
    esp_ota_handle_t handle = 0;
    result = esp_ota_begin(target, OTA_SIZE_UNKNOWN, &handle);
    size_t total = 0;
    while (result == ESP_OK) {
        const size_t read = std::fread(buffer.get(), 1, 4096, file);
        if (read == 0) {
            if (std::ferror(file) != 0) result = ESP_FAIL;
            break;
        }
        result = esp_ota_write(handle, buffer.get(), read);
        total += read;
    }
    std::fclose(file);
    if (result == ESP_OK) result = esp_ota_end(handle);
    else (void)esp_ota_abort(handle);
    if (result == ESP_OK) {
        esp_app_desc_t candidate{};
        const esp_app_desc_t* running = esp_app_get_description();
        result = esp_ota_get_partition_description(target, &candidate);
        if (result == ESP_OK && !newer_version(candidate.version, running->version)) {
            ESP_LOGE(kTag, "Rejected replay/downgrade version=%s running=%s",
                     candidate.version, running->version);
            result = ESP_ERR_INVALID_VERSION;
        }
    }
    if (result == ESP_OK) {
        (void)remove(kAppliedPath);
        (void)remove(kAppliedSignaturePath);
        if (rename(kSignaturePath, kAppliedSignaturePath) != 0) {
            ESP_LOGE(kTag, "Could not quarantine applied update files");
            result = ESP_FAIL;
        } else if (rename(kUpdatePath, kAppliedPath) != 0) {
            (void)rename(kAppliedSignaturePath, kSignaturePath);
            ESP_LOGE(kTag, "Could not quarantine applied update files");
            result = ESP_FAIL;
        }
    }
    if (result == ESP_OK) {
        result = esp_ota_set_boot_partition(target);
        if (result != ESP_OK) {
            (void)rename(kAppliedPath, kUpdatePath);
            (void)rename(kAppliedSignaturePath, kSignaturePath);
        }
    }
    if (result == ESP_OK) {
        ESP_LOGI(kTag, "SD firmware update accepted (%u bytes); restarting",
                 static_cast<unsigned>(total));
    }
    board::sd_unlock();
    if (result == ESP_OK) esp_restart();
    return result;
}

}  // namespace dormhub::ota
