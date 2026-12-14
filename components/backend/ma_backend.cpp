#include "adapters.hpp"
#include "sonokids/artwork.hpp"
#include "sonokids/ma_client.hpp"
#include <mutex>

namespace sonokids::backend_detail {
namespace {

class MusicAssistantBackend final : public Backend {
public:
    bool configure(const Config& config) override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            config_ = config;
        }
        return client_.configure(config);
    }
    bool start() override { return client_.start(); }
    void stop() override {} // MaClient joins its worker when released.
    Status status() override { return client_.status(); }
    bool players(std::vector<Player>& out, std::string& error) override { return client_.players(out, error); }
    bool browse(const std::string& source, const std::string& search, unsigned offset, unsigned limit,
                LibraryPage& page, std::string& error) override {
        if (!client_.browse(source, search, offset, limit, page, error)) return false;
        // Only same-server image-proxy paths can ever be fetched.
        for (auto& tile : page.items)
            if (!valid_artwork_path(tile.image)) tile.image.clear();
        return true;
    }
    bool test_connection(std::string& error) override { return client_.test_connection(error); }
    bool validate_tile(Tile& tile, std::string& error) override { return client_.validate_tile(tile, error); }
    bool play_tile(const std::string& id, std::string& error) override { return client_.play_tile(id, error); }
    bool pause(std::string& error) override { return client_.pause(error); }
    bool resume(std::string& error) override { return client_.resume(error); }
    bool volume(unsigned value, std::string& error, const std::string& expected_output) override {
        return client_.volume(value, error, expected_output);
    }
    bool child_volume(unsigned percent, std::string& error, const std::string& expected_output) override {
        return client_.child_volume(percent, error, expected_output);
    }
    bool artwork(const Tile& tile, std::vector<uint8_t>& bytes, std::string& error) override {
        Config config;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            config = config_;
        }
        return fetch_artwork(config, tile.image, bytes, error);
    }

private:
    std::mutex mutex_;
    Config config_;
    MaClient client_;
};

} // namespace

BackendInfo music_assistant_info() {
    return {
        {"music_assistant", "Music Assistant",
         {{"album", "Albums", true}, {"playlist", "Playlists", true}, {"track", "Tracks", true}}, false},
        []() -> std::unique_ptr<Backend> { return std::make_unique<MusicAssistantBackend>(); },
        [](const Config& config) { return !config.ma_url.empty() && !config.ma_token.empty(); },
        [](const Config& a, const Config& b) {
            return a.ma_url == b.ma_url && a.ma_token == b.ma_token && a.ma_ca == b.ma_ca;
        },
        [](const Config& before, const Config& after, std::string& error) {
            const auto profile = profile_of(after, "music_assistant");
            if (after.ma_url != before.ma_url && (!profile.output_id.empty() || !profile.tiles.empty())) {
                error = "Clear the output and tiles before changing the Music Assistant server";
                return false;
            }
            return true;
        },
    };
}

} // namespace sonokids::backend_detail
