#pragma once
#include "esp_codec_dev.h"
enum { CODEC_I2S_MODE_STD };
struct codec_init_cfg_t {
    int in_mode;
    int out_mode;
    bool in_use_tdm;
    bool reuse_dev;
};
int init_codec(codec_init_cfg_t *);
esp_codec_dev_handle_t get_playback_handle();
esp_codec_dev_handle_t get_record_handle();
uint32_t get_playback_refill_overflows();
