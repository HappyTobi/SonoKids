#include "sonokids/update.hpp"
#include "esp_ota_ops.h"

namespace sonokids {

bool Update::confirm_healthy(bool board_ok, bool storage_ok) {
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    const esp_partition_t* running = esp_ota_get_running_partition();
    if (!running) return false;
    esp_err_t result = esp_ota_get_state_partition(running, &state);
    if (!board_ok || !storage_ok) {
        // Never invalidate an initial USB image or strand a device without a bootable fallback.
        if (result == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY &&
            esp_ota_check_rollback_is_possible())
            esp_ota_mark_app_invalid_rollback_and_reboot();
        return false; // Also keep recovery/debugging available if rollback itself failed.
    }
    if (result == ESP_ERR_NOT_FOUND) return true;
    if (result != ESP_OK) return false;
    if (state == ESP_OTA_IMG_PENDING_VERIFY)
        return esp_ota_mark_app_valid_cancel_rollback() == ESP_OK;
    return state == ESP_OTA_IMG_VALID || state == ESP_OTA_IMG_UNDEFINED;
}

} // namespace sonokids
