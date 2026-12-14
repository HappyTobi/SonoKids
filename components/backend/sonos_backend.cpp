#include "adapters.hpp"
#include "sonokids/sonos_content.hpp"
#include "sonokids/sonos_control.hpp"
#include "sonokids/sonos_discovery.hpp"
#include "sonokids/sonos_http.hpp"
#include "sonokids/sonos_xml.hpp"
#include "sonokids/volume.hpp"
#include "esp_pthread.h"
#include "esp_timer.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

namespace sonokids::backend_detail {
namespace {
using namespace std::chrono_literals;

int64_t now_ms() { return esp_timer_get_time() / 1000; }
constexpr size_t artwork_limit = 256 * 1024;
constexpr unsigned discovery_ms = 2500;
constexpr int name_timeout_ms = 400;
constexpr int64_t name_budget_ms = 2500;
constexpr size_t name_reply_limit = 4096;

std::string fold_title(std::string text) {
    for (auto& ch : text)
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    return text;
}

struct SourceSpec {
    const char* id;
    sonos::ContentSource source;
    const char* root;
};
constexpr SourceSpec source_specs[] = {
    {"favorites", sonos::ContentSource::favorites, "FV:2"},
    {"sonos_playlists", sonos::ContentSource::playlists, "SQ:"},
    {"album", sonos::ContentSource::library, "A:ALBUM"},
    {"track", sonos::ContentSource::library, "A:TRACKS"},
    {"playlist", sonos::ContentSource::library, "A:PLAYLISTS"},
};

class SonosBackend final : public Backend {
public:
    SonosBackend() : controller_(transport_, now_ms) {}
    ~SonosBackend() override { stop(); }

    bool configure(const Config& config) override {
        std::lock_guard<std::timed_mutex> io(io_);
        bool host_changed;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            host_changed = config.sonos_host != config_.sonos_host || !configured_;
            if (config.output_id != config_.output_id) last_refresh_ = 0;
            config_ = config;
            if (!host_changed) return true; // Curation/output edits keep the live connection state.
            household_.clear();
            configured_ = false;
            failures_ = 0;
            last_discovery_ = 0;
        }
        if (config.sonos_host.empty()) return true;
        std::string error;
        if (!controller_.configure(config.sonos_host, error)) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        configured_ = true;
        return true;
    }

    bool start() override {
        std::lock_guard<std::mutex> lock(lifecycle_);
        if (worker_.joinable()) return true;
        auto previous = esp_pthread_get_default_config();
        esp_pthread_get_cfg(&previous);
        auto config = previous;
        config.stack_size = 12288;
        config.thread_name = "sonos_control";
        config.inherit_cfg = false;
        if (esp_pthread_set_cfg(&config) != ESP_OK) return false;
        stop_ = false;
        worker_ = std::thread([this] { run(); });
        config.stack_size = 6144;
        config.thread_name = "sonos_events";
        esp_pthread_set_cfg(&config);
        // Without the listener, state simply comes from polling.
        events_ = listener_.start([this](const std::string& remote, const sonos::NotifyHead& head,
                                         const std::string& body) { return on_event(remote, head, body); });
        esp_pthread_set_cfg(&previous);
        return true;
    }

    void stop() override {
        std::lock_guard<std::mutex> lock(lifecycle_);
        stop_ = true;
        if (worker_.joinable()) worker_.join();
        listener_.stop();
        events_ = false;
        subscriptions_.clear();
    }

    Status status() override {
        Status status;
        Config config;
        bool configured;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            config = config_;
            configured = configured_;
        }
        if (config.sonos_host.empty() || !configured) {
            status.error = "Enter the address of one Sonos speaker in the parent page";
            return status;
        }
        auto state = controller_.state();
        if (state.output_id != config.output_id) { // Never report another output's playback state.
            const auto error = state.error;
            state = {};
            state.error = error;
        }
        status.connected = state.connected;
        status.known_idle = state.known_idle;
        status.mutation_pending = state.mutation_pending;
        status.playing = state.playing;
        status.paused = state.paused;
        status.can_volume = state.can_volume;
        status.volume = state.volume;
        status.error = state.error;
        if (config.output_id.empty()) {
            status.error = "Choose a Sonos room or group in the parent page";
            status.connected = state.connected || reachable_;
        }
        return status;
    }

    bool players(std::vector<Player>& out, std::string& error) override {
        out.clear();
        std::vector<sonos::Output> outputs;
        if (!read([&] { return controller_.outputs(outputs, error); }, error)) return false;
        for (const auto& output : outputs)
            out.push_back({output.id, output.name, output.members, true, true});
        reachable_ = true;
        return true;
    }

    bool browse(const std::string& source, const std::string& search, unsigned offset, unsigned limit,
                LibraryPage& page, std::string& error) override {
        page = {};
        const auto* spec = find_spec(source);
        if (!spec) { error = "Unknown Sonos source"; return false; }
        const bool library_search = !search.empty() && spec->source == sonos::ContentSource::library;
        const auto title_filter = library_search ? std::string{} : fold_title(search);
        std::string household;
        if (!current_household(household, error)) return false;
        sonos::MediaReference ref{household, spec->source,
                                  library_search ? sonos::search_object(spec->root, search) : spec->root};
        sonos::Controller::BrowseResult result;
        if (!read([&] { return controller_.browse(ref, false, offset, limit, result, error); }, error)) return false;
        const auto next_offset = offset + static_cast<unsigned>(result.entries.size());
        if (result.entries.empty() && next_offset < result.total) {
            error = "Sonos browse did not advance";
            return false;
        }
        for (const auto& entry : result.entries) {
            if (!title_filter.empty() && fold_title(entry.title).find(title_filter) == std::string::npos) continue;
            const auto type = sonos::media_type_of(entry);
            if (type.empty() || entry.title.empty()) continue; // Stations, shortcuts, unsupported items.
            Tile tile;
            if (!make_tile(household, spec->source, entry, type, tile)) continue;
            page.items.push_back(std::move(tile));
        }
        page.has_more = next_offset < result.total;
        if (page.has_more) page.next_offset = next_offset;
        return true;
    }

    bool test_connection(std::string& error) override {
        std::vector<Player> outputs;
        std::string household;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            household_.clear();
        }
        return players(outputs, error) && current_household(household, error);
    }

    bool validate_tile(Tile& tile, std::string& error) override {
        sonos::DidlEntry entry;
        sonos::MediaReference ref;
        if (!lookup(tile, ref, entry, error)) return false;
        const auto type = sonos::media_type_of(entry);
        if (type.empty() || type != tile.media_type) {
            error = "This Sonos item cannot be played from a tile (station, shortcut or changed type)"; return false;
        }
        Tile canonical;
        if (!make_tile(ref.household, ref.source, entry, type, canonical) || canonical.id != tile.id) {
            error = "Sonos item identity is not canonical"; return false;
        }
        canonical.custom_title = tile.custom_title;
        tile = std::move(canonical);
        return true;
    }

    bool play_tile(const std::string& id, std::string& error) override {
        Config config = snapshot();
        if (config.output_id.empty()) { error = "Choose a Sonos room or group in the parent page"; return false; }
        const Tile* tile = nullptr;
        for (const auto& candidate : config.tiles) if (candidate.id == id) { tile = &candidate; break; }
        if (!tile) { error = "Only configured tiles can be played"; return false; }
        sonos::DidlEntry entry;
        sonos::MediaReference ref;
        if (!lookup(*tile, ref, entry, error)) return false;
        if (sonos::media_type_of(entry) != tile->media_type || entry.title != tile->title) {
            error = "This Sonos item changed; ask a parent to add it again"; return false;
        }
        sonos::PlayItem item;
        if (!sonos::playback_item(entry, item.uri, item.metadata, error)) return false;
        return write([&] { return controller_.play(config.output_id, item, error); }, error);
    }

    bool pause(std::string& error) override {
        const auto output = snapshot().output_id;
        if (output.empty()) { error = "Choose a Sonos room or group in the parent page"; return false; }
        return write([&] { return controller_.pause(output, error); }, error);
    }

    bool resume(std::string& error) override {
        const auto output = snapshot().output_id;
        if (output.empty()) { error = "Choose a Sonos room or group in the parent page"; return false; }
        return write([&] { return controller_.resume(output, error); }, error);
    }

    bool volume(unsigned value, std::string& error, const std::string& expected_output) override {
        const auto output = snapshot().output_id;
        if (output.empty()) { error = "Choose a Sonos room or group in the parent page"; return false; }
        if (!expected_output.empty() && expected_output != output) {
            error = "Selected output changed; volume was not sent"; return false;
        }
        if (value > 100) { error = "Volume must be between 0 and 100"; return false; }
        return write([&] { return controller_.volume(output, value, error); }, error);
    }

    bool child_volume(unsigned percent, std::string& error, const std::string& expected_output) override {
        const auto config = snapshot();
        if (config.output_id.empty()) { error = "Choose a Sonos room or group in the parent page"; return false; }
        if (expected_output != config.output_id) {
            error = "Selected output changed; volume was not sent"; return false;
        }
        if (percent > 100) { error = "Volume must be between 0 and 100"; return false; }
        const auto now = now_ms();
        if (now - last_child_volume_ < 400) { error = "Volume changes too quickly; please wait"; return false; }
        last_child_volume_ = now;
        const unsigned level = speaker_volume(percent, config.max_volume);
        return write([&] { return controller_.volume(config.output_id, level, error); }, error);
    }

    bool artwork(const Tile& tile, std::vector<uint8_t>& bytes, std::string& error) override {
        bytes.clear();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!configured_) { error = "Enter the address of one Sonos speaker in the parent page"; return false; }
        }
        std::string url;
        if (!sonos::artwork_url(tile.image, controller_.hosts(), url, error)) return false;
        // Not serialized with control: cover downloads must never delay a child's tap.
        if (!sonos::fetch_image(url, artwork_limit, bytes, error)) return false;
        const bool jpeg = bytes.size() >= 3 && bytes[0] == 0xff && bytes[1] == 0xd8 && bytes[2] == 0xff;
        const bool png = bytes.size() >= 8 && bytes[0] == 0x89 && bytes[1] == 'P' && bytes[2] == 'N' && bytes[3] == 'G';
        if (!jpeg && !png) { bytes.clear(); error = "Cover art is not a JPEG or PNG image"; return false; }
        return true;
    }

    bool discover(std::vector<DiscoveredDevice>& devices, std::string& error) override {
        devices.clear();
        std::vector<sonos::DiscoveredSpeaker> found;
        if (!sonos::discover_speakers(discovery_ms, found, error)) return false;
        const auto deadline = now_ms() + name_budget_ms;
        const std::string action = "GetZoneAttributes";
        const std::string service = "urn:schemas-upnp-org:service:DeviceProperties:1";
        const auto body = sonos::soap_envelope(service, action, {});
        devices.reserve(found.size());
        for (const auto& speaker : found) {
            auto& device = devices.emplace_back(DiscoveredDevice{speaker.host, {}});
            const auto remaining = deadline - now_ms();
            if (remaining <= 0) continue;
            sonos::HttpTransport probe(static_cast<int>(std::min<int64_t>(remaining, name_timeout_ms)));
            const auto reply = probe.post({speaker.host, "/DeviceProperties/Control", service, action,
                                           body, false, name_reply_limit});
            if (reply.kind != sonos::HttpReply::Kind::response || reply.status != 200) continue;
            std::map<std::string, std::string> attributes;
            std::string fault, parse_error;
            if (sonos::soap_response(reply.body, action, name_reply_limit, attributes, fault, parse_error) ==
                sonos::SoapParse::response) {
                const auto name = attributes.find("CurrentZoneName");
                if (name != attributes.end()) device.name = std::move(name->second);
            }
        }
        return true;
    }

private:
    static const SourceSpec* find_spec(const std::string& id) {
        for (const auto& spec : source_specs) if (id == spec.id) return &spec;
        return nullptr;
    }

    static bool make_tile(const std::string& household, sonos::ContentSource source,
                          const sonos::DidlEntry& entry, const std::string& type, Tile& tile) {
        std::string key, error;
        if (!sonos::media_key({household, source, entry.id}, key, error) || entry.title.size() > 256) return false;
        tile = {};
        tile.id = sonos::tile_id(key);
        tile.title = entry.title;
        tile.uri = key;
        tile.media_type = type;
        if (entry.art.size() <= 2048) tile.image = entry.art;
        return true;
    }

    Config snapshot() {
        std::lock_guard<std::mutex> lock(mutex_);
        return config_;
    }

    bool lookup(const Tile& tile, sonos::MediaReference& ref, sonos::DidlEntry& entry, std::string& error) {
        if (!sonos::parse_media_key(tile.uri, ref, error)) return false;
        std::string household;
        if (!current_household(household, error)) return false;
        if (ref.household != household) {
            error = "This tile belongs to a different Sonos household"; return false;
        }
        sonos::Controller::BrowseResult result;
        if (!read([&] { return controller_.browse(ref, true, 0, 1, result, error); }, error)) return false;
        if (result.entries.size() != 1 || result.entries[0].id != ref.object_id) {
            error = "This Sonos item no longer exists"; return false;
        }
        entry = std::move(result.entries[0]);
        return true;
    }

    bool current_household(std::string& household, std::string& error) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!configured_) { error = "Enter the address of one Sonos speaker in the parent page"; return false; }
            if (!household_.empty()) { household = household_; return true; }
        }
        if (!read([&] { return controller_.household(household, error); }, error)) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        household_ = household;
        return true;
    }

    // All speaker I/O is serialized here so background polling never makes a
    // child's tap fail with "busy"; nothing is sent until the lock is held.
    template <class F> bool read(F operation, std::string& error) {
        std::unique_lock<std::timed_mutex> io(io_, std::defer_lock);
        if (!io.try_lock_for(4s)) { error = "Sonos is busy; try again"; return false; }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!configured_) { error = "Enter the address of one Sonos speaker in the parent page"; return false; }
        }
        return operation();
    }
    template <class F> bool write(F operation, std::string& error) {
        if (!read(operation, error)) return false;
        last_refresh_ = 0; // Re-poll promptly after a change.
        return true;
    }

    void run() {
        while (!stop_) {
            const auto config = snapshot();
            const int64_t interval = poll_interval_ms();
            if (config.output_id.empty()) subscriptions_.clear();
            if (!config.output_id.empty() && now_ms() - last_refresh_ >= interval) {
                std::unique_lock<std::timed_mutex> io(io_, std::try_to_lock);
                bool ready;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    ready = configured_;
                }
                if (io.owns_lock() && ready) {
                    std::string error;
                    if (controller_.refresh(config.output_id, error)) {
                        failures_ = 0;
                        remember_household();
                    } else {
                        ++failures_;
                    }
                    last_refresh_ = now_ms();
                    io.unlock();
                    if (failures_ >= 3) rediscover();
                    else if (!failures_) subscribe(config.output_id);
                }
            }
            std::this_thread::sleep_for(200ms);
        }
    }

    // Healthy event subscriptions only slow polling down: known_idle (and with it
    // the OTA idle gate) still needs a real poll within Controller::fresh_ms.
    int64_t poll_interval_ms() const { return events_ && subscriptions_.healthy() ? 12000 : 5000; }

    void subscribe(const std::string& output_id) {
        std::string ip;
        const auto state = controller_.state();
        if (!events_ || state.output_id != output_id || state.host.empty() ||
            !sonos::EventListener::local_address(ip)) return;
        subscriptions_.update(output_id, state.host, state.group,
                              "http://" + ip + ":" + std::to_string(sonos::EventListener::port));
    }

    bool on_event(const std::string& remote, const sonos::NotifyHead& head, const std::string& body) {
        const auto hosts = controller_.hosts();
        if (std::find(hosts.begin(), hosts.end(), remote) == hosts.end()) return false; // Only known speakers.
        sonos::EventUpdate update;
        std::string output, error;
        if (!subscriptions_.accept(head, output, error) || !sonos::parse_notify_body(body, update, error)) {
            if (!output.empty()) controller_.invalidate_idle(output);
            return false;
        }
        if (output != snapshot().output_id) return false;
        controller_.apply_event(output, update);
        return true;
    }

    // Called with io_ held after a successful poll so rediscovery can verify speakers later.
    void remember_household() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!household_.empty()) return;
        }
        std::string household, error;
        if (!controller_.household(household, error)) return;
        std::lock_guard<std::mutex> lock(mutex_);
        household_ = household;
    }

    // The saved speaker stopped answering (e.g. new DHCP address): look for
    // speakers of the same household and use them as in-memory fallbacks.
    void rediscover() {
        if (now_ms() - last_discovery_ < 60000 && last_discovery_ != 0) return;
        last_discovery_ = now_ms();
        std::string household;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            household = household_;
        }
        if (household.empty()) return; // Never adopt speakers without a verified household.
        std::vector<sonos::DiscoveredSpeaker> found;
        std::string error;
        if (!sonos::discover_speakers(discovery_ms, found, error)) return;
        std::vector<std::string> hosts;
        for (const auto& speaker : found)
            if (speaker.household == household) hosts.push_back(speaker.host);
        if (!hosts.empty()) controller_.learn_hosts(hosts);
    }

    sonos::HttpTransport transport_;
    sonos::Controller controller_;
    sonos::HttpEventTransport event_transport_;
    sonos::EventSubscriptions subscriptions_{event_transport_, now_ms};
    sonos::EventListener listener_;
    std::atomic<bool> events_{false};
    std::timed_mutex io_;
    std::mutex mutex_, lifecycle_;
    Config config_;
    std::string household_;
    bool configured_ = false;
    std::atomic<bool> stop_{false}, reachable_{false};
    std::atomic<int64_t> last_refresh_{0}, last_child_volume_{0}, last_discovery_{0};
    std::atomic<unsigned> failures_{0};
    std::thread worker_;
};

} // namespace

BackendInfo sonos_info() {
    return {
        {"sonos", "Sonos",
         {{"favorites", "Sonos favourites", true},
          {"sonos_playlists", "Sonos playlists", true},
          {"album", "Library albums", true},
          {"track", "Library tracks", true},
          {"playlist", "Library playlists", true}},
         true},
        []() -> std::unique_ptr<Backend> { return std::make_unique<SonosBackend>(); },
        [](const Config& config) { return !config.sonos_host.empty(); },
        [](const Config& a, const Config& b) { return a.sonos_host == b.sonos_host; },
        [](const Config&, const Config&, std::string&) { return true; },
    };
}

} // namespace sonokids::backend_detail
