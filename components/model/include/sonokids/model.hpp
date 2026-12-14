#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace sonokids {

constexpr unsigned config_version = 4;
constexpr size_t max_tiles = 48;

struct Tile {
    std::string id;
    std::string title;
    std::string uri;
    std::string media_type; // track, album, playlist
    std::string image;
    std::string custom_title{};

    const std::string& display_title() const { return custom_title.empty() ? title : custom_title; }
};

constexpr const char* default_backend = "music_assistant";

// Output and curated shelf belonging to one backend. The active backend's
// profile lives in Config::output_id/tiles; inactive ones are kept in profiles.
struct Profile {
    std::string output_id;
    std::vector<Tile> tiles;
};

struct Config {
    unsigned version = config_version;
    std::string backend = default_backend;
    std::string sonos_host;
    std::map<std::string, Profile> profiles;
    std::string wifi_ssid;
    std::string wifi_password;
    std::string ma_url;
    std::string ma_token;
    std::string ma_ca;
    std::string output_id;
    std::vector<Tile> tiles;
    bool auto_update = true;
    std::string release_repo;
    unsigned display_rotation = 0;
    unsigned max_volume = 30;
    unsigned display_brightness = 100;
};

struct WifiNetwork {
    std::string ssid;
    int rssi = -100;
    bool secured = true;
};

struct Player {
    std::string id;
    std::string name;
    std::vector<std::string> members;
    bool available = false;
    bool can_volume = false;
};

struct Status {
    bool connected = false;
    bool known_idle = false;
    bool mutation_pending = false;
    bool playing = false;
    bool paused = false;
    bool can_volume = false;
    int volume = -1;
    std::string error;
    std::string update;
    std::string version;
    std::string service;   // Display name of the active backend, e.g. "Music Assistant".
    uint32_t context = 0;  // Changes whenever the backend instance or its connection changes.
};

inline Profile profile_of(const Config& config, const std::string& backend) {
    if (backend == config.backend) return {config.output_id, config.tiles};
    const auto found = config.profiles.find(backend);
    return found == config.profiles.end() ? Profile{} : found->second;
}

struct BackendSource {
    std::string id;     // Browse type sent to App::browse.
    std::string label;
    bool searchable = false;
};

struct BackendOption {
    std::string id;
    std::string name;
    std::vector<BackendSource> sources;
    bool discovery = false;
};

struct DiscoveredDevice {
    std::string host;
    std::string name; // Optional: the address is usable even when no name is available.
};

struct LibraryPage {
    std::vector<Tile> items;
    bool has_more = false;
    unsigned next_offset = 0;
};

// All calls may originate on the UI or web-server task; implementations serialize access.
class App {
public:
    virtual ~App() = default;
    virtual Config configuration() = 0;
    virtual bool configure(const Config&, std::string& error) = 0;
    virtual Status status() = 0;
    virtual bool players(std::vector<Player>&, std::string& error) = 0;
    virtual bool browse(const std::string& type, const std::string& search,
                        unsigned offset, unsigned limit, LibraryPage&, std::string& error) = 0;
    virtual bool test_connection(std::string& error) = 0;
    virtual bool play_tile(const std::string& id, std::string& error) = 0;
    virtual bool pause(std::string& error) = 0;
    virtual bool resume(std::string& error) = 0;
    virtual bool volume(unsigned value, std::string& error, const std::string& expected_output = "") = 0;
    virtual bool child_volume(unsigned percent, std::string& error, const std::string& expected_output = "") = 0;
    virtual bool scan_wifi(std::vector<WifiNetwork>&, std::string& error) = 0;
    // Fetches bounded cover bytes for a curated or freshly browsed tile via the active backend.
    virtual bool artwork(const Tile&, std::vector<uint8_t>& bytes, std::string& error) = 0;
    virtual std::vector<BackendOption> backends() { return {}; }
    virtual bool discover(const std::string& backend, std::vector<DiscoveredDevice>& devices, std::string& error) {
        (void)backend; (void)devices;
        error = "Discovery is not supported";
        return false;
    }
};

} // namespace sonokids
