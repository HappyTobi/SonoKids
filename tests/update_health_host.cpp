#include "sonokids/update.hpp"
#include "esp_ota_ops.h"
#include <cassert>

namespace {
esp_partition_t partition;
bool running = true;
esp_ota_img_states_t state = ESP_OTA_IMG_PENDING_VERIFY;
esp_err_t state_result = ESP_OK;
esp_err_t mark_result = ESP_OK;
bool fallback = true;
int rollback_calls = 0, confirm_calls = 0, fallback_checks = 0;
void reset() {
    running = true;
    state = ESP_OTA_IMG_PENDING_VERIFY;
    state_result = mark_result = ESP_OK;
    fallback = true;
    rollback_calls = confirm_calls = fallback_checks = 0;
}
}

const esp_partition_t* esp_ota_get_running_partition() { return running ? &partition : nullptr; }
esp_err_t esp_ota_get_state_partition(const esp_partition_t*, esp_ota_img_states_t* output) {
    *output = state;
    return state_result;
}
bool esp_ota_check_rollback_is_possible() { ++fallback_checks; return fallback; }
esp_err_t esp_ota_mark_app_invalid_rollback_and_reboot() { ++rollback_calls; return mark_result; }
esp_err_t esp_ota_mark_app_valid_cancel_rollback() { ++confirm_calls; return mark_result; }

int main() {
    using sonokids::Update;
    for (bool board : {false, true}) {
        for (bool storage : {false, true}) {
            if (board && storage) continue;
            reset();
            assert(!Update::confirm_healthy(board, storage));
            assert(rollback_calls == 1 && confirm_calls == 0 && fallback_checks == 1);
        }
    }
    reset();
    fallback = false;
    assert(!Update::confirm_healthy(false, true));
    assert(!rollback_calls && !confirm_calls);

    for (auto initial_state : {ESP_OTA_IMG_NEW, ESP_OTA_IMG_VALID, ESP_OTA_IMG_UNDEFINED,
                               ESP_OTA_IMG_INVALID, ESP_OTA_IMG_ABORTED}) {
        reset();
        state = initial_state;
        assert(!Update::confirm_healthy(false, false));
        assert(!rollback_calls && !confirm_calls && !fallback_checks);
    }
    for (int error : {ESP_ERR_NOT_FOUND, -1}) {
        reset();
        state_result = error;
        assert(!Update::confirm_healthy(false, false));
        assert(!rollback_calls && !confirm_calls && !fallback_checks);
    }
    reset();
    running = false;
    assert(!Update::confirm_healthy(false, false) && !rollback_calls);
    reset();
    mark_result = -1;
    assert(!Update::confirm_healthy(false, true) && rollback_calls == 1);

    reset();
    assert(Update::confirm_healthy(true, true));
    assert(confirm_calls == 1 && !rollback_calls && !fallback_checks);
    reset();
    mark_result = -1;
    assert(!Update::confirm_healthy(true, true) && confirm_calls == 1);
    for (auto initial_state : {ESP_OTA_IMG_VALID, ESP_OTA_IMG_UNDEFINED}) {
        reset();
        state = initial_state;
        assert(Update::confirm_healthy(true, true) && !confirm_calls && !rollback_calls);
    }
    reset();
    state_result = ESP_ERR_NOT_FOUND;
    assert(Update::confirm_healthy(true, true) && !confirm_calls);
    reset();
    state_result = -1;
    assert(!Update::confirm_healthy(true, true) && !confirm_calls);
}
