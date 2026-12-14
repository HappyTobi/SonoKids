#include "measure.hpp"
#include "sdkconfig.h"

#if CONFIG_SONOKIDS_MEASURE
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include <fcntl.h>

namespace sonokids::measure {
namespace {
const char* tag = "measure";

unsigned open_sockets() {
    unsigned count = 0;
    for (int fd = LWIP_SOCKET_OFFSET; fd < LWIP_SOCKET_OFFSET + CONFIG_LWIP_MAX_SOCKETS; ++fd)
        if (fcntl(fd, F_GETFL, 0) >= 0) ++count;
    return count;
}

void report() {
    static unsigned max_sockets = 0;
    const unsigned sockets = open_sockets();
    if (sockets > max_sockets) max_sockets = sockets;
    ESP_LOGI(tag, "heap internal free=%u min=%u largest=%u; psram free=%u min=%u largest=%u; sockets=%u max=%u/%d",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
             static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)),
             sockets, max_sockets, CONFIG_LWIP_MAX_SOCKETS);
    static TaskStatus_t tasks[32];
    const auto count = uxTaskGetSystemState(tasks, sizeof(tasks) / sizeof(tasks[0]), nullptr);
    if (!count) {
        ESP_LOGW(tag, "Task stack snapshot exceeds measurement buffer");
        return;
    }
    for (UBaseType_t i = 0; i < count; ++i) {
        ESP_LOGI(tag, "stack unused min bytes: %s=%u", tasks[i].pcTaskName,
                 static_cast<unsigned>(tasks[i].usStackHighWaterMark));
    }
}
} // namespace

void start() {
    if (xTaskCreate([](void*) {
        for (;;) { report(); vTaskDelay(pdMS_TO_TICKS(10000)); }
    }, "measure", 4096, nullptr, 1, nullptr) != pdPASS)
        ESP_LOGE(tag, "Measurement task allocation failed");
}
} // namespace sonokids::measure
#else
namespace sonokids::measure { void start() {} }
#endif
