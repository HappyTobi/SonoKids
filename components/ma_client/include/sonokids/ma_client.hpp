#pragma once

#include "sonokids/model.hpp"
#include <memory>

namespace sonokids {

// Only curated tile IDs are accepted by the child-facing playback API.
class MaClient {
public:
    MaClient();
    ~MaClient();
    MaClient(const MaClient&) = delete;
    MaClient& operator=(const MaClient&) = delete;

    bool configure(const Config&);
    bool start();
    Status status();
    bool players(std::vector<Player>&, std::string& error);
    bool browse(const std::string& type, const std::string& search,
                unsigned offset, unsigned limit, LibraryPage&, std::string& error);
    bool test_connection(std::string& error);
    // Parent-only metadata validation; does not enqueue or play anything.
    bool validate_tile(Tile& tile, std::string& error);
    bool play_tile(const std::string& id, std::string& error);
    bool pause(std::string& error);
    bool resume(std::string& error);
    bool volume(unsigned value, std::string& error, const std::string& expected_output = "");
    bool child_volume(unsigned percent, std::string& error, const std::string& expected_output = "");

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace sonokids
