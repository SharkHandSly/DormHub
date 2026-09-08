#pragma once
#include <cstdio>
#define ESP_LOGI(tag, fmt, ...) std::printf("%s: " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGE(tag, fmt, ...) std::fprintf(stderr, "%s: " fmt "\n", tag, ##__VA_ARGS__)
