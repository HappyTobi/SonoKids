#include "sonokids/ma_client.hpp"
#include "protocol.hpp"
#include "esp_websocket_client.h"
#include <atomic>
#include <cassert>
#include <chrono>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

using namespace sonokids;
using namespace sonokids::ma;
using Clock = std::chrono::steady_clock;
struct FakeSocket {
    esp_event_handler_t callback = nullptr;
    void* context = nullptr;
    bool authed = false;
    std::thread reply;
    ~FakeSocket() { if (reply.joinable()) reply.join(); }
};
static std::mutex calls_mutex;
static std::vector<std::string> calls;
static std::atomic<bool> drop_play{false};
static std::atomic<bool> delay_play{false};
static std::atomic<bool> reject_auth{false};
static std::atomic<int> sockets{0};
static std::string socket_url;
static bool verified_ca = false;

static void emit(FakeSocket* socket, const std::string& message) {
    // Both websocket continuation frames and IDF buffer slicing, with interleaved ping.
    const size_t split = message.size() / 2;
    esp_websocket_event_data_t data{};
    data.op_code = 1; data.fin = false; data.payload_len = static_cast<int>(split);
    data.data_ptr = message.data(); data.data_len = 2;
    socket->callback(socket->context, "", WEBSOCKET_EVENT_DATA, &data);
    data.data_ptr += 2; data.payload_offset = 2; data.data_len = static_cast<int>(split) - 2;
    socket->callback(socket->context, "", WEBSOCKET_EVENT_DATA, &data);
    data.op_code = 9; data.fin = true; data.payload_len = data.data_len = 0; data.payload_offset = 0;
    socket->callback(socket->context, "", WEBSOCKET_EVENT_DATA, &data);
    data.op_code = 0; data.fin = true;
    data.payload_len = data.data_len = static_cast<int>(message.size() - split);
    data.data_ptr = message.data() + split;
    socket->callback(socket->context, "", WEBSOCKET_EVENT_DATA, &data);
}
esp_websocket_client_handle_t esp_websocket_client_init(const esp_websocket_client_config_t* cfg) {
    assert(cfg->disable_auto_reconnect && !cfg->skip_cert_common_name_check);
    socket_url = cfg->uri;
    verified_ca = cfg->cert_pem != nullptr;
    ++sockets; return new FakeSocket;
}
esp_err_t esp_websocket_register_events(FakeSocket* s, int, esp_event_handler_t callback, void* ctx) {
    s->callback = callback; s->context = ctx; return ESP_OK;
}
esp_err_t esp_websocket_client_start(FakeSocket* s) {
    s->callback(s->context, "", WEBSOCKET_EVENT_CONNECTED, nullptr);
    emit(s, "{\"schema_version\":65,\"min_supported_schema_version\":28,"
            "\"server_version\":\"2.10.15\",\"sdk_version\":\"test\"}");
    return ESP_OK;
}
esp_err_t esp_websocket_client_stop(FakeSocket* s) {
    s->callback(s->context, "", WEBSOCKET_EVENT_DISCONNECTED, nullptr); return ESP_OK;
}
esp_err_t esp_websocket_client_destroy(FakeSocket* s) { delete s; --sockets; return ESP_OK; }
int esp_websocket_client_send_text(FakeSocket* s, const char* payload, int length, TickType_t) {
    auto message = parse_message(std::string(payload, length));
    assert(message);
    const auto command = str(message.get(), "command");
    const auto id = str(message.get(), "message_id");
    {
        std::lock_guard<std::mutex> lock(calls_mutex);
        calls.push_back(command);
    }
    const auto prefix = "{\"message_id\":\"" + id + "\",";
    if (command == "auth") {
        assert(str(field(message.get(), "args"), "token") == "test-only-token");
        if (reject_auth) {
            emit(s, prefix + "\"error_code\":5,\"details\":\"test-only-token secret\"}");
            return length;
        }
        s->authed = true;
        emit(s, prefix + "\"result\":{\"user_id\":\"test\"}}");
        return length;
    }
    assert(s->authed); // Every connection must authenticate before any normal command.
    if (command == "players/get") {
        emit(s, prefix + "\"result\":{\"player_id\":\"output\",\"name\":\"Output\","
                "\"available\":true,\"playback_state\":\"idle\",\"volume_level\":25,"
                "\"supported_features\":[\"volume_set\",\"pause\"]}}");
    } else if (command == "player_queues/get_active_queue") {
        emit(s, prefix + "\"result\":{\"queue_id\":\"queue\",\"available\":true,\"active\":true,\"state\":\"idle\"}}");
    } else if (command == "music/item_by_uri") {
        emit(s, prefix + "\"result\":{\"uri\":\"library://track/42\",\"media_type\":\"track\","
                "\"name\":\"Track\",\"available\":true}}");
    } else if (command == "player_queues/play_media") {
        if (delay_play) {
            if (s->reply.joinable()) s->reply.join();
            s->reply = std::thread([s, prefix] {
                std::this_thread::sleep_for(std::chrono::seconds(9));
                emit(s, prefix + "\"result\":null}");
            });
        } else if (!drop_play) emit(s, prefix + "\"result\":null}");
    } else if (command == "players/all") {
        emit(s, prefix + "\"result\":[{\"player_id\":\"output\",\"name\":\"Output\","
                "\"available\":true}],\"partial\":true}");
        emit(s, "{\"event\":\"player_updated\",\"object_id\":\"output\",\"data\":{}}");
        // A late response with another ID must not complete the current command.
        emit(s, "{\"message_id\":\"unrelated\",\"result\":null}");
        emit(s, prefix + "\"result\":[{\"player_id\":\"group\",\"name\":\"Group\","
                "\"available\":true}],\"partial\":false}");
    } else emit(s, prefix + "\"result\":{}}");
    return length;
}
static void await_connected(MaClient& client) {
    const auto deadline = Clock::now() + std::chrono::seconds(3);
    while (!client.status().connected && Clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    assert(client.status().connected);
}
static int count_calls(const std::string& command) {
    std::lock_guard<std::mutex> lock(calls_mutex);
    int total = 0;
    for (const auto& c : calls) if (c == command) ++total;
    return total;
}
int main() {
    Config cfg;
    cfg.ma_url = "https://ma.invalid";
    cfg.ma_ca = "test-ca-placeholder";
    cfg.ma_token = "test-only-token";
    cfg.output_id = "output";
    cfg.tiles.push_back({"safe", "Track", "library://track/42", "track", ""});
    {
        MaClient client;
        assert(client.configure(cfg) && client.start());
        await_connected(client);
        std::string error;
        std::vector<Player> players;
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        const auto refreshes = count_calls("players/get");
        assert(client.players(players, error) && players.size() == 2);
        const auto event_deadline = Clock::now() + std::chrono::seconds(2);
        while (count_calls("players/get") == refreshes && Clock::now() < event_deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        assert(count_calls("players/get") > refreshes);
        assert(socket_url == "wss://ma.invalid/ws" && verified_ca);
        assert(client.test_connection(error));
        delay_play = true;
        const auto slow_started = Clock::now();
        assert(client.play_tile("safe", error));
        assert(Clock::now() - slow_started >= std::chrono::seconds(9));
        assert(client.status().connected);
        delay_play = false;
        std::this_thread::sleep_for(std::chrono::milliseconds(410));
        drop_play = true;
        const auto started = Clock::now();
        assert(!client.play_tile("safe", error));
        const auto elapsed = Clock::now() - started;
        assert(elapsed >= std::chrono::seconds(60) && elapsed < std::chrono::seconds(63));
        assert(error.find("uncertain") != std::string::npos);
        assert(error.find("player_queues/play_media") != std::string::npos);
        await_connected(client);
        {
            std::lock_guard<std::mutex> lock(calls_mutex);
            int plays = 0;
            for (const auto& command : calls) if (command == "player_queues/play_media") ++plays;
            assert(plays == 2); // Reconnect did not replay the uncertain mutation.
        }
        auto invalid = cfg; invalid.ma_url = "https://token@ma.invalid";
        assert(!client.configure(invalid));
        assert(!client.status().connected && !client.status().known_idle);
        assert(client.status().error.find("test-only-token") == std::string::npos);
    }
    assert(sockets == 0);
    {
        MaClient client;
        auto no_ca = cfg; no_ca.ma_ca.clear();
        assert(!client.configure(no_ca));
        assert(client.status().error.find("TLS requires") != std::string::npos);
        auto lan = cfg; lan.ma_url = "http://ma.invalid"; lan.ma_ca.clear();
        assert(client.configure(lan));
        std::string error;
        assert(client.test_connection(error)); // Synchronous connection without a worker.
        assert(socket_url == "ws://ma.invalid/ws" && !verified_ca);
    }
    assert(sockets == 0);
    {
        MaClient client;
        reject_auth = true;
        assert(client.configure(cfg) && client.start());
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        assert(!client.status().connected);
        assert(client.status().error.find("secret") == std::string::npos);
        assert(client.status().error.find("test-only-token") == std::string::npos);
    }
    assert(sockets == 0);
    std::cout << "MA transport: delayed playback acknowledgement, bounded 60s timeout and no replay passed\n";
}
