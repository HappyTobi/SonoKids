#pragma once
#include <cstddef>
#include <cstdint>
#include "freertos/FreeRTOS.h"
using esp_event_base_t = const char*;
using esp_err_t = int;
constexpr esp_err_t ESP_OK = 0;
constexpr int WEBSOCKET_EVENT_ANY = -1;
enum { WEBSOCKET_EVENT_ERROR, WEBSOCKET_EVENT_CONNECTED, WEBSOCKET_EVENT_DISCONNECTED,
       WEBSOCKET_EVENT_DATA, WEBSOCKET_EVENT_CLOSED };
struct FakeSocket;
using esp_websocket_client_handle_t = FakeSocket*;
using esp_event_handler_t = void (*)(void*, esp_event_base_t, int32_t, void*);
struct esp_websocket_event_data_t {
    const char* data_ptr;
    int data_len;
    bool fin;
    uint8_t op_code;
    int payload_len;
    int payload_offset;
};
struct esp_websocket_client_config_t {
    const char* uri = nullptr;
    bool disable_auto_reconnect = false;
    int buffer_size = 0;
    int task_stack = 0;
    int network_timeout_ms = 0;
    size_t ping_interval_sec = 0;
    int pingpong_timeout_sec = 0;
    bool skip_cert_common_name_check = false;
    const char* cert_pem = nullptr;
    esp_err_t (*crt_bundle_attach)(void*) = nullptr;
};
esp_websocket_client_handle_t esp_websocket_client_init(const esp_websocket_client_config_t*);
esp_err_t esp_websocket_register_events(esp_websocket_client_handle_t, int, esp_event_handler_t, void*);
esp_err_t esp_websocket_client_start(esp_websocket_client_handle_t);
esp_err_t esp_websocket_client_stop(esp_websocket_client_handle_t);
esp_err_t esp_websocket_client_destroy(esp_websocket_client_handle_t);
int esp_websocket_client_send_text(esp_websocket_client_handle_t, const char*, int, TickType_t);
