#pragma once

#include <cstdint>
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

struct Config {
    unsigned version = config_version;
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
};

struct LibraryPage {
    std::vector<Tile> items;
    bool has_more = false;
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
};

} // namespace sonokids
