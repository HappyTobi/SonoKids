#pragma once
#include <cstddef>
using esp_err_t = int;
constexpr esp_err_t ESP_OK = 0;
struct esp_pthread_cfg_t { size_t stack_size = 0; int prio = 0; bool inherit_cfg = false; const char* thread_name = nullptr; };
inline esp_pthread_cfg_t esp_pthread_get_default_config() { return {}; }
inline esp_err_t esp_pthread_get_cfg(esp_pthread_cfg_t*) { return ESP_OK; }
inline esp_err_t esp_pthread_set_cfg(const esp_pthread_cfg_t*) { return ESP_OK; }
