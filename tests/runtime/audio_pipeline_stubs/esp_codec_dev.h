#pragma once
#include <cstdint>
using esp_codec_dev_handle_t = void *;
constexpr int ESP_CODEC_DEV_OK = 0;
struct esp_codec_dev_sample_info_t {
    uint8_t bits_per_sample;
    uint8_t channel;
    uint16_t channel_mask;
    uint32_t sample_rate;
    uint16_t mclk_multiple;
};
int esp_codec_dev_open(esp_codec_dev_handle_t, esp_codec_dev_sample_info_t *);
int esp_codec_dev_close(esp_codec_dev_handle_t);
int esp_codec_dev_write(esp_codec_dev_handle_t, void *, int);
int esp_codec_dev_read(esp_codec_dev_handle_t, void *, int);
int esp_codec_dev_set_out_vol(esp_codec_dev_handle_t, int);
int esp_codec_dev_set_out_mute(esp_codec_dev_handle_t, bool);
