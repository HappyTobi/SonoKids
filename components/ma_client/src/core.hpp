#pragma once

#include "sonokids/model.hpp"
#include "cJSON.h"
#include <chrono>
#include <memory>
#include <mutex>

namespace sonokids::ma {

struct JsonDelete { void operator()(cJSON* p) const { cJSON_Delete(p); } };
using Json = std::unique_ptr<cJSON, JsonDelete>;
inline Json object() { return Json(cJSON_CreateObject()); }
inline const cJSON* field(const cJSON* p, const char* key) {
    return cJSON_GetObjectItemCaseSensitive(p, key);
}
inline std::string text(const cJSON* p) {
    return cJSON_IsString(p) && p->valuestring ? p->valuestring : "";
}
inline std::string str(const cJSON* p, const char* key) { return text(field(p, key)); }
inline bool yes(const cJSON* p, const char* key) { return cJSON_IsTrue(field(p, key)); }
bool feature(const cJSON*, const char*);
bool websocket_url(const Config&, std::string&, std::string&);

// rpc never retries. A timeout/disconnect has an uncertain outcome, not a queued command.
class Wire {
public:
    virtual ~Wire() = default;
    virtual bool configure(const Config&, std::string&) = 0;
    virtual bool connect(std::string&) = 0;
    virtual bool connected() const = 0;
    virtual bool rpc(const char*, const cJSON*, Json&, std::string&) = 0;
    virtual std::string version() const = 0;
    virtual bool dirty() = 0;
    virtual uint64_t revision() const { return 0; }
};

class Controller {
public:
    explicit Controller(Wire& w) : wire_(w) {}
    bool configure(const Config&);
    bool start();
    bool start_failed(const std::string&);
    void tick(); // Called only by the owning client's background worker.
    Status status();
    bool players(std::vector<Player>&, std::string&);
    bool browse(const std::string&, const std::string&, unsigned, unsigned,
                LibraryPage&, std::string&);
    bool test_connection(std::string&);
    bool validate_tile(Tile&, std::string&);
    bool play_tile(const std::string&, std::string&);
    bool pause(std::string&);
    bool resume(std::string&);
    bool volume(unsigned, std::string&, const std::string& expected_output = "");
    bool child_volume(unsigned, std::string&, const std::string& expected_output = "");

private:
    struct Snapshot {
        std::string player_id;
        std::string queue_id;
        std::string state;
        std::string player_state;
        bool pause = false;
        bool volume = false;
        bool group_volume = false;
        int level = -1;
        uint64_t revision = 0;
        bool unstable = false;
    };
    bool ready(std::string&);
    bool snapshot(const Config&, Snapshot&, std::string&);
    bool snapshot_once(const Config&, Snapshot&, std::string&);
    bool refresh(const Config&, std::string&);
    bool mutate(const char*, const std::string&, unsigned, std::string&,
                const std::string& expected_output = "");
    bool fail(std::string&, const std::string&, bool unknown = false);
    void publish(const Snapshot&);
    Wire& wire_;
    std::mutex operation_;
    std::mutex state_;
    Config config_;
    Status status_;
    uint64_t state_revision_ = 0;
    bool configured_ = false;
    bool started_ = false;
    unsigned backoff_ = 1;
    std::chrono::steady_clock::time_point next_connect_{};
    std::chrono::steady_clock::time_point next_refresh_{};
    std::chrono::steady_clock::time_point last_mutation_{};
};

} // namespace sonokids::ma
