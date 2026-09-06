#include "dormhub/voice.hpp"

#include <atomic>
#include <cstdlib>
#include <iterator>

#include "dormhub/audio.hpp"
#include "dormhub/event.hpp"
#include "dormhub/event_bus.hpp"
#include "esp_heap_caps.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_mn_iface.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "model_path.h"

namespace dormhub::voice {
namespace {

constexpr char kTag[] = "voice";
const esp_mn_iface_t* s_multinet;
model_iface_data_t* s_model;
std::atomic_bool s_listening{false};
std::atomic_bool s_task_running{false};

struct Command { int id; const char* grammar; const char* label; };
constexpr Command kCommands[]{
    {1, "xia yi ye", "下一页"}, {2, "fan hui shou ye", "返回首页"},
    {3, "kai shi zhuan zhu", "开始专注"}, {4, "zan ting zhuan zhu", "暂停专注"},
    {5, "jie shu zhuan zhu", "结束专注"}, {6, "chuang jian nao zhong", "创建闹钟"},
    {7, "guan bi nao zhong", "关闭闹钟"}, {8, "wan cheng ren wu", "完成任务"},
    {9, "jing yin", "静音"}, {10, "qu xiao jing yin", "取消静音"},
    {11, "bei fen shu ju", "备份数据"},
};

void recognition_task(void*) {
    const int chunk = s_multinet->get_samp_chunksize(s_model);
    auto* stereo = static_cast<int16_t*>(heap_caps_malloc(
        static_cast<size_t>(chunk) * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    auto* mono = static_cast<int16_t*>(heap_caps_malloc(
        static_cast<size_t>(chunk) * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (stereo != nullptr && mono != nullptr && audio::begin_capture() == ESP_OK) {
        while (s_listening) {
            if (audio::read_capture(stereo, static_cast<size_t>(chunk) * 2 * sizeof(int16_t)) != ESP_OK)
                break;
            for (int i = 0; i < chunk; ++i) mono[i] = stereo[i * 2];
            if (s_multinet->detect(s_model, mono) == ESP_MN_STATE_DETECTED) {
                const esp_mn_results_t* result = s_multinet->get_results(s_model);
                if (result != nullptr && result->num > 0) {
                    Event event{};
                    event.type = EventType::kVoiceCommand;
                    event.source = EventSource::kVoice;
                    event.value_u32 = result->command_id[0];
                    event.timestamp_us = esp_timer_get_time();
                    (void)EventBus::instance().publish(event, 0);
                    ESP_LOGI(kTag, "recognized id=%d text=%s probability=%.2f",
                             result->command_id[0], command_text(result->command_id[0]),
                             result->prob[0]);
                    s_listening = false;
                }
            }
        }
        audio::end_capture();
    }
    std::free(stereo);
    std::free(mono);
    s_multinet->clean(s_model);
    s_task_running = false;
    vTaskDelete(nullptr);
}

}  // namespace

esp_err_t initialize() {
    if (!audio::available()) return ESP_ERR_INVALID_STATE;
    srmodel_list_t* models = esp_srmodel_init("model");
    if (models == nullptr) return ESP_ERR_NOT_FOUND;
    char* model_name = esp_srmodel_filter(models, ESP_MN_PREFIX, ESP_MN_CHINESE);
    if (model_name == nullptr) return ESP_ERR_NOT_FOUND;
    s_multinet = esp_mn_handle_from_name(model_name);
    if (s_multinet == nullptr) return ESP_ERR_NOT_FOUND;
    s_model = s_multinet->create(model_name, 6000);
    if (s_model == nullptr) return ESP_ERR_NO_MEM;
    esp_err_t result = esp_mn_commands_alloc(s_multinet, s_model);
    if (result != ESP_OK) {
        s_multinet->destroy(s_model);
        s_model = nullptr;
        return result;
    }
    for (const auto& command : kCommands) {
        result = esp_mn_commands_add(command.id, command.grammar);
        if (result != ESP_OK) {
            ESP_LOGE(kTag, "invalid command grammar: %s", command.grammar);
            (void)esp_mn_commands_free();
            s_multinet->destroy(s_model);
            s_model = nullptr;
            return result;
        }
    }
    if (esp_mn_commands_update() != nullptr) {
        ESP_LOGE(kTag, "command graph update failed");
        (void)esp_mn_commands_free();
        s_multinet->destroy(s_model);
        s_model = nullptr;
        return ESP_FAIL;
    }
    ESP_LOGI(kTag, "ESP-SR MultiNet ready with %u private offline commands",
             static_cast<unsigned>(std::size(kCommands)));
    return ESP_OK;
}

esp_err_t start_push_to_talk() {
    if (s_model == nullptr || s_task_running.exchange(true)) return ESP_ERR_INVALID_STATE;
    s_listening = true;
    if (xTaskCreatePinnedToCore(recognition_task, "dormhub_ptt", 10240, nullptr, 6,
                                nullptr, 1) != pdPASS) {
        s_listening = false;
        s_task_running = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void stop_push_to_talk() { s_listening = false; }
bool listening() { return s_listening || s_task_running; }

const char* command_text(int command_id) {
    for (const auto& command : kCommands) if (command.id == command_id) return command.label;
    return "未知命令";
}

}  // namespace dormhub::voice
