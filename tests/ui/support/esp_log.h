#pragma once
#include <cstdio>
#define ESP_LOGI(tag, ...) do { std::printf(__VA_ARGS__); std::puts(""); } while (false)
#define ESP_LOGW(tag, ...) ESP_LOGI(tag, __VA_ARGS__)
