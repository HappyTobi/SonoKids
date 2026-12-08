#pragma once
#include "esp_websocket_client.h"
struct esp_pthread_cfg_t {
    size_t stack_size = 3072;
    const char* thread_name = "test";
    bool inherit_cfg = false;
};
inline esp_pthread_cfg_t esp_pthread_get_default_config() { return {}; }
inline esp_err_t esp_pthread_get_cfg(esp_pthread_cfg_t*) { return 1; }
inline esp_err_t esp_pthread_set_cfg(const esp_pthread_cfg_t*) { return ESP_OK; }
