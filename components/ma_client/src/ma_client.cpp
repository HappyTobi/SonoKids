#include "sonokids/ma_client.hpp"
#include "sonokids/diagnostics.hpp"
#include "core.hpp"
#include "protocol.hpp"
#include "esp_log.h"
#include "esp_pthread.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"
#if CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include "esp_crt_bundle.h"
#endif
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <thread>

namespace sonokids {
namespace {
using namespace ma;
constexpr auto timeout = std::chrono::seconds(8);
std::chrono::seconds response_timeout(const std::string& command) {
    if (command == "player_queues/play_media") return std::chrono::seconds(60);
    if (command == "music/item_by_uri" || command == "music/search") return std::chrono::seconds(30);
    return timeout;
}

class EspWire final : public Wire {
public:
    ~EspWire() override { close(); }

    bool configure(const Config& cfg, std::string& error) override {
        close();
        std::string url;
        if (!websocket_url(cfg, url, error)) return false;
#if !CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
        if (url.compare(0, 6, "wss://") == 0 && cfg.ma_ca.empty()) {
            error = "TLS requires a custom CA or the IDF certificate bundle";
            return false;
        }
#endif
        std::lock_guard<std::mutex> lock(mutex_);
        config_ = cfg;
        url_ = std::move(url);
        version_.clear();
        watched_player_ = cfg.output_id;
        watched_queue_.clear();
        protocol_error_.clear();
        frames_.reset();
        return true;
    }

    bool connect(std::string& error) override {
        close();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            failed_ = false;
            greeting_ = false;
            protocol_error_.clear();
            frames_.reset();
        }
        esp_websocket_client_config_t options{};
        options.uri = url_.c_str();
        options.disable_auto_reconnect = true;
        options.buffer_size = 2048;
        options.task_stack = 8192;
        options.network_timeout_ms = 5000;
        options.ping_interval_sec = 20;
        options.pingpong_timeout_sec = 10;
        options.skip_cert_common_name_check = false;
        if (!config_.ma_ca.empty()) options.cert_pem = config_.ma_ca.c_str();
#if CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
        else options.crt_bundle_attach = esp_crt_bundle_attach;
#endif
        client_ = esp_websocket_client_init(&options);
        if (!client_) { error = "Music Assistant transport initialization failed"; return false; }
        if (esp_websocket_register_events(client_, WEBSOCKET_EVENT_ANY, event, this) != ESP_OK ||
            esp_websocket_client_start(client_) != ESP_OK) {
            error = "Music Assistant transport start failed";
            close();
            return false;
        }
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (!condition_.wait_for(lock, timeout, [&] { return greeting_ || failed_; })) {
                broken("Music Assistant server greeting timed out");
            }
            if (failed_ || !greeting_) {
                error = protocol_error_.empty() ? "Music Assistant connection failed" : protocol_error_;
                return false;
            }
        }
        auto args = object();
        cJSON_AddStringToObject(args.get(), "token", config_.ma_token.c_str());
        Json result;
        if (!rpc("auth", args.get(), result, error)) return false;
        if (!cJSON_IsTrue(result.get()) &&
            !(cJSON_IsObject(result.get()) && result->child)) {
            error = "Music Assistant authentication failed";
            std::lock_guard<std::mutex> lock(mutex_);
            broken(error.c_str());
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (failed_ || !socket_connected_) {
            error = "Music Assistant disconnected during authentication";
            return false;
        }
        authenticated_ = true;
        dirty_ = true;
        ++revision_;
        diagnostics().record("Music Assistant", "Connected and authenticated", false);
        return true;
    }

    bool connected() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return authenticated_ && socket_connected_ && !failed_;
    }

    std::string version() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return version_;
    }

    bool dirty() override {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool value = dirty_;
        dirty_ = false;
        return value;
    }
    uint64_t revision() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return revision_;
    }

    bool rpc(const char* command, const cJSON* args, Json& result, std::string& error) override {
        result.reset();
        error.clear();
        auto request = object();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!socket_connected_ || failed_ ||
                (!authenticated_ && std::string(command) != "auth")) {
                error = "Music Assistant disconnected";
                return false;
            }
            const auto id = std::to_string(++sequence_);
            reply_.begin(id);
            cJSON_AddStringToObject(request.get(), "message_id", id.c_str());
        }
        cJSON_AddStringToObject(request.get(), "command", command);
        cJSON_AddItemToObject(request.get(), "args", cJSON_Duplicate(args, true));
        char* encoded = cJSON_PrintUnformatted(request.get());
        if (!encoded) { error = "Command allocation failed"; return false; }
        const auto length = std::char_traits<char>::length(encoded);
        const auto sent = esp_websocket_client_send_text(
            client_, encoded, static_cast<int>(length), pdMS_TO_TICKS(5000));
        // The token is sent only in the authenticated websocket command, never HTTP headers/URLs.
        std::free(encoded);
        std::unique_lock<std::mutex> lock(mutex_);
        if (sent != static_cast<int>(length)) {
            broken("Music Assistant send failed");
            error = protocol_error_;
            return false;
        }
        if (!condition_.wait_for(lock, response_timeout(command), [&] {
                return reply_.done || failed_ || !socket_connected_;
            })) {
            broken(("Music Assistant " + std::string(command) + " response timed out").c_str());
        }
        if (failed_ || !socket_connected_) {
            error = protocol_error_.empty() ? "Music Assistant disconnected" : protocol_error_;
            return false;
        }
        if (!reply_.error.empty()) {
            error = reply_.error;
            return false;
        }
        if (!reply_.done || !reply_.result) {
            error = "Missing Music Assistant response";
            return false;
        }
        result = std::move(reply_.result);
        if (std::string(command) == "players/get")
            watched_player_ = str(result.get(), "player_id");
        else if (std::string(command) == "player_queues/get_active_queue")
            watched_queue_ = str(result.get(), "queue_id");
        return true;
    }

private:
    void close() {
        // Never stop/destroy from an IDF websocket callback, or while holding its mutex.
        if (client_) {
            esp_websocket_client_stop(client_);
            esp_websocket_client_destroy(client_);
            client_ = nullptr;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        authenticated_ = socket_connected_ = greeting_ = false;
        failed_ = true;
        frames_.reset();
        reply_.begin("");
        condition_.notify_all();
    }

    void broken(const char* error) {
        if (!failed_ || protocol_error_ != error) diagnostics().record("MA transport", error);
        failed_ = true;
        authenticated_ = false;
        protocol_error_ = error;
        frames_.reset();
        condition_.notify_all();
    }

    static void event(void* context, esp_event_base_t, int32_t event_id, void* data) {
        static_cast<EspWire*>(context)->on_event(event_id,
            static_cast<esp_websocket_event_data_t*>(data));
    }

    void on_event(int32_t id, const esp_websocket_event_data_t* data) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (id == WEBSOCKET_EVENT_CONNECTED) {
            socket_connected_ = true;
            return;
        }
        if (id == WEBSOCKET_EVENT_DISCONNECTED || id == WEBSOCKET_EVENT_CLOSED ||
            id == WEBSOCKET_EVENT_ERROR) {
            socket_connected_ = false;
            broken("Music Assistant connection lost (check network, TLS CA and server)");
            return;
        }
        if (id != WEBSOCKET_EVENT_DATA || failed_ || !data) return;
        if (data->payload_len < 0 || data->payload_offset < 0 || data->data_len < 0) {
            broken("Invalid websocket payload length");
            return;
        }
        std::string message, error;
        if (!frames_.feed(data->op_code, data->fin, data->payload_len,
                          data->payload_offset, data->data_ptr, data->data_len, message, error)) {
            broken("Invalid or oversized Music Assistant websocket message");
            return;
        }
        if (message.empty()) return;
        auto parsed = parse_message(message);
        if (!parsed) { broken("Malformed Music Assistant JSON"); return; }
        if (!greeting_) {
            if (!server_info(parsed.get(), version_, error)) {
                broken("Incompatible Music Assistant API (client schema 65, minimum 28)");
                return;
            }
            greeting_ = true;
            condition_.notify_all();
            return;
        }
        if (field(parsed.get(), "event")) {
            const auto type = str(parsed.get(), "event");
            const auto target = str(parsed.get(), "object_id");
            const bool relevant = target.empty() || target == config_.output_id ||
                                  target == watched_player_ || target == watched_queue_;
            if (type == "application_shutdown") {
                broken("Music Assistant server is stopping");
                return;
            }
            if ((relevant && (type.compare(0, 6, "player") == 0 ||
                              type.compare(0, 6, "queue_") == 0)) ||
                type == "providers_updated" || type == "core_state_updated") {
                dirty_ = true;
                ++revision_;
            }
            return;
        }
        if (reply_.accept(parsed.get()) && reply_.done) condition_.notify_all();
    }

    Config config_;
    std::string url_;
    esp_websocket_client_handle_t client_ = nullptr;
    mutable std::mutex mutex_;
    std::condition_variable condition_;
    Frames frames_;
    Reply reply_;
    std::string version_;
    std::string watched_player_;
    std::string watched_queue_;
    std::string protocol_error_;
    uint64_t sequence_ = 0;
    uint64_t revision_ = 0;
    bool socket_connected_ = false;
    bool authenticated_ = false;
    bool greeting_ = false;
    bool failed_ = true;
    bool dirty_ = false;
};
} // namespace

struct MaClient::Impl {
    EspWire wire;
    ma::Controller controller{wire};
    std::atomic<bool> stop{false};
    std::thread worker;
    std::mutex lifecycle;

    ~Impl() {
        stop = true;
        if (worker.joinable()) worker.join();
    }
};

MaClient::MaClient() : impl_(new Impl) {
    // These libraries can dump websocket payloads at verbose log levels.
    esp_log_level_set("websocket_client", ESP_LOG_NONE);
    esp_log_level_set("transport_ws", ESP_LOG_NONE);
    esp_log_level_set("TRANSPORT_WS", ESP_LOG_NONE);
}
MaClient::~MaClient() = default;
bool MaClient::configure(const Config& config) { return impl_->controller.configure(config); }
bool MaClient::start() {
    std::lock_guard<std::mutex> lock(impl_->lifecycle);
    if (!impl_->controller.start()) return false;
    if (!impl_->worker.joinable()) {
        auto previous = esp_pthread_get_default_config();
        esp_pthread_get_cfg(&previous);
        auto config = previous;
        config.stack_size = 16384;
        config.thread_name = "ma_control";
        config.inherit_cfg = false;
        if (esp_pthread_set_cfg(&config) != ESP_OK)
            return impl_->controller.start_failed("Music Assistant worker configuration failed");
        Impl* const state = impl_.get();
#if defined(__cpp_exceptions)
        try {
#endif
        impl_->worker = std::thread([state] {
            while (!state->stop) {
                state->controller.tick();
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        });
#if defined(__cpp_exceptions)
        } catch (...) {
            esp_pthread_set_cfg(&previous);
            return impl_->controller.start_failed("Music Assistant worker creation failed");
        }
#endif
        esp_pthread_set_cfg(&previous);
    }
    return true;
}
Status MaClient::status() { return impl_->controller.status(); }
bool MaClient::players(std::vector<Player>& out, std::string& error) {
    return impl_->controller.players(out, error);
}
bool MaClient::browse(const std::string& type, const std::string& search,
                     unsigned offset, unsigned limit, LibraryPage& out, std::string& error) {
    return impl_->controller.browse(type, search, offset, limit, out, error);
}
bool MaClient::test_connection(std::string& error) { return impl_->controller.test_connection(error); }
bool MaClient::validate_tile(Tile& tile, std::string& error) {
    return impl_->controller.validate_tile(tile, error);
}
bool MaClient::play_tile(const std::string& id, std::string& error) {
    return impl_->controller.play_tile(id, error);
}
bool MaClient::pause(std::string& error) { return impl_->controller.pause(error); }
bool MaClient::resume(std::string& error) { return impl_->controller.resume(error); }
bool MaClient::volume(unsigned value, std::string& error, const std::string& expected_output) {
    return impl_->controller.volume(value, error, expected_output);
}
bool MaClient::child_volume(unsigned percent, std::string& error, const std::string& expected_output) {
    return impl_->controller.child_volume(percent, error, expected_output);
}

} // namespace sonokids
