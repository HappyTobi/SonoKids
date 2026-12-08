#include "sonokids/board.hpp"
#include "sonokids/diagnostics.hpp"
#include "sonokids/ma_client.hpp"
#include "sonokids/network.hpp"
#include "sonokids/parent.hpp"
#include "sonokids/ui.hpp"
#include "sonokids/update.hpp"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <algorithm>
#include <atomic>
#include <mutex>

namespace sonokids {
class Application final : public App {
public:
    Application()
        : update_({
              [this](const std::function<void()>& operation) {
                  std::unique_lock<std::recursive_mutex> lock(mutex_, std::try_to_lock);
                  if (!lock.owns_lock()) return false;
                  const auto state = ma_.status();
                  if (!state.connected || !state.known_idle || state.mutation_pending) return false;
                  updating_ = true;
                  operation();
                  updating_ = false;
                  return true;
              },
              [this]() { return ma_.status(); },
              [](bool active) { board::flash_mode(active); },
          }) {}

    bool start(std::string& error) {
        const auto init = nvs_flash_init();
        if (init != ESP_OK) {
            error = std::string("NVS initialization failed; existing data preserved: ") + esp_err_to_name(init);
            return false;
        }
        if (!settings_.load(config_, error) && error != "Not configured") return false;
        diagnostics().configure(config_);
        diagnostics().record("Device", "Sonokids started; log history resets on restart", false);
        error.clear();
        if (!network_.start(config_, error)) return false;
        if (!config_.ma_url.empty() && !config_.ma_token.empty() &&
            (!ma_.configure(config_) || !ma_.start())) {
            error = "Music Assistant task startup failed"; return false;
        }
        if (!parent_.start(*this, error)) return false;
        update_.configure(config_);
        if (!update_.start()) { error = "Update task startup failed"; return false; }
        storage_ok_ = storage_check();
        refresh_hint();
        if (xTaskCreate([](void* context) {
                auto& self = *static_cast<Application*>(context);
                while (true) {
                    self.refresh_hint();
                    vTaskDelay(pdMS_TO_TICKS(1000));
                }
            }, "local_setup", 4096, this, 2, nullptr) != pdPASS) {
            error = "Local setup supervisor startup failed"; return false;
        }
        return true;
    }

    Config configuration() override {
        std::lock_guard<std::mutex> lock(config_mutex_);
        return config_;
    }

    bool configure(const Config& candidate, std::string& error) override {
        std::unique_lock<std::recursive_mutex> lock(mutex_, std::try_to_lock);
        if (!lock.owns_lock() || updating_) { error = "Device busy; configuration was not saved"; return false; }
        if (!validate_config(candidate, error)) return false;
        Config next = candidate;
        if (next.ma_url != config_.ma_url && (!next.output_id.empty() || !next.tiles.empty())) {
            error = "Clear the output and tiles before changing the Music Assistant server";
            return false;
        }
        if (next.output_id != config_.output_id && !next.output_id.empty()) {
            std::vector<Player> outputs;
            if (!ma_.players(outputs, error)) return false;
            if (std::none_of(outputs.begin(), outputs.end(), [&](const Player& p) {
                    return p.id == next.output_id && p.available;
                })) {
                error = "Choose one available output returned by this Music Assistant server";
                return false;
            }
        }
        for (auto& tile : next.tiles) {
            const auto prior = std::find_if(config_.tiles.begin(), config_.tiles.end(), [&](const Tile& old) {
                return old.id == tile.id && old.uri == tile.uri && old.media_type == tile.media_type;
            });
            if (prior == config_.tiles.end()) {
                if (!ma_.validate_tile(tile, error)) return false;
            } else {
                // Parent ordering changes do not replace trusted canonical metadata.
                const auto custom_title = tile.custom_title;
                tile = *prior;
                tile.custom_title = custom_title;
            }
        }
        board::flash_mode(true);
        const bool saved = settings_.save(next, error);
        board::flash_mode(false);
        if (!saved) return false;
        diagnostics().configure(next);
        const bool connection_ready = !next.ma_url.empty() && !next.ma_token.empty();
        const bool ma_configured = ma_.configure(next);
        if (connection_ready && (!ma_configured || !ma_.start())) {
            error = "Configuration saved, but MA reconfiguration failed; restart the device";
            {
                std::lock_guard<std::mutex> snapshot(config_mutex_);
                config_ = next;
            }
            return false;
        }
        const bool wifi_changed = next.wifi_ssid != config_.wifi_ssid || next.wifi_password != config_.wifi_password;
        {
            std::lock_guard<std::mutex> snapshot(config_mutex_);
            config_ = next;
        }
        update_.configure(next);
        if (wifi_changed) network_change_at_ = esp_timer_get_time() + 1500000;
        return true;
    }

    Status status() override {
        auto state = ma_.status();
        state.version = esp_app_get_description()->version;
        state.update = update_.status();
        return state;
    }

    bool players(std::vector<Player>& output, std::string& error) override {
        return ma_.players(output, error);
    }
    bool browse(const std::string& type, const std::string& search, unsigned offset, unsigned limit,
                LibraryPage& page, std::string& error) override {
        return ma_.browse(type, search, offset, limit, page, error);
    }
    bool test_connection(std::string& error) override {
        return mutate([&] { return ma_.test_connection(error); }, error);
    }
    bool play_tile(const std::string& id, std::string& error) override {
        return mutate([&] { return ma_.play_tile(id, error); }, error);
    }
    bool pause(std::string& error) override { return mutate([&] { return ma_.pause(error); }, error); }
    bool resume(std::string& error) override { return mutate([&] { return ma_.resume(error); }, error); }
    bool volume(unsigned value, std::string& error, const std::string& expected_output) override {
        return mutate([&] { return ma_.volume(value, error, expected_output); }, error);
    }
    bool child_volume(unsigned percent, std::string& error, const std::string& expected_output) override {
        return mutate([&] { return ma_.child_volume(percent, error, expected_output); }, error);
    }
    bool scan_wifi(std::vector<WifiNetwork>& networks, std::string& error) override {
        return mutate([&] { return network_.scan(networks, error); }, error);
    }

    void tick() {
        const int64_t pending = network_change_at_.load();
        if (pending && esp_timer_get_time() >= pending) {
            std::unique_lock<std::recursive_mutex> lock(mutex_, std::try_to_lock);
            if (lock.owns_lock() && !updating_) {
                std::string error;
                network_change_at_ = 0;
                if (!network_.configure(config_, error)) ESP_LOGE("app", "%s", error.c_str());
            }
        }
    }
    std::string setup_hint() {
        std::lock_guard<std::mutex> lock(display_mutex_);
        return display_hint_;
    }
    bool storage_ok() const { return storage_ok_; }

private:
    void refresh_hint() {
        std::string text = network_.setup_hint();
        {
            std::lock_guard<std::mutex> lock(display_mutex_);
            display_hint_ = std::move(text);
        }
    }
    template <class F> bool mutate(F operation, std::string& error) {
        std::unique_lock<std::recursive_mutex> lock(mutex_, std::try_to_lock);
        if (!lock.owns_lock() || updating_) {
            error = "Device busy; action was not sent";
            return false;
        }
        return operation();
    }
    bool storage_check() {
        nvs_handle_t handle;
        if (nvs_open("health", NVS_READWRITE, &handle) != ESP_OK) return false;
        uint32_t count = 0;
        const auto read = nvs_get_u32(handle, "boot", &count);
        bool ok = read == ESP_OK || read == ESP_ERR_NVS_NOT_FOUND;
        if (ok) ok = nvs_set_u32(handle, "boot", count + 1) == ESP_OK && nvs_commit(handle) == ESP_OK;
        uint32_t verify = 0;
        if (ok) ok = nvs_get_u32(handle, "boot", &verify) == ESP_OK && verify == count + 1;
        nvs_close(handle);
        return ok;
    }
    std::recursive_mutex mutex_;
    std::mutex config_mutex_;
    std::mutex display_mutex_;
    std::string display_hint_;
    bool updating_ = false, storage_ok_ = false;
    std::atomic<int64_t> network_change_at_{0};
    Config config_;
    Settings settings_;
    MaClient ma_;
    Network network_;
    ParentServer parent_;
    Update update_;
};
}

extern "C" void app_main() {
    using namespace sonokids;
    const auto board_error = board::init();
    if (board_error != ESP_OK) {
        ESP_LOGE("app", "Local board initialization failed: %s", esp_err_to_name(board_error));
        Update::confirm_healthy(false, false);
        return; // Pending OTA remains unconfirmed and rolls back on the next boot.
    }
    static Application app;
    std::string error;
    if (!app.start(error)) {
        ESP_LOGE("app", "Startup failed: %s", error.c_str());
        Update::confirm_healthy(false, false);
        auto* message = lv_label_create(lv_screen_active());
        lv_obj_set_width(message, 450);
        lv_label_set_text(message, ("Startup failed. Data preserved.\n" + error).c_str());
        lv_obj_center(message);
        while (true) { board::tick(); lv_timer_handler(); vTaskDelay(pdMS_TO_TICKS(10)); }
    }
    Ui ui;
    ui.start(app, app.setup_hint());
    const int64_t boot = esp_timer_get_time();
    int64_t last_hint = 0;
    bool health_checked = false;
    while (true) {
        app.tick();
        const auto now = esp_timer_get_time();
        if (now - last_hint >= 1000000) {
            ui.setup_hint(app.setup_hint(), false);
            last_hint = now;
        }
        ui.tick();
        board::tick();
        lv_timer_handler();
        if (!health_checked && now - boot > 3000000) {
            health_checked = true;
            if (!Update::confirm_healthy(board::healthy(), app.storage_ok()))
                ESP_LOGE("app", "Boot health not confirmed; check board/storage diagnostics");
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
