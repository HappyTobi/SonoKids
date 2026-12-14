#pragma once

#include "sonokids/model.hpp"
#include <memory>
#include <string>
#include <vector>

namespace sonokids {

// One music backend implementation. Application, parent page and child UI use
// only this interface; adding a backend means one adapter plus one registry entry.
// Implementations serialize their own state; Application serializes mutations.
class Backend {
public:
    virtual ~Backend() = default;
    // Applies the full configuration without blocking on the network.
    virtual bool configure(const Config&) = 0;
    virtual bool start() = 0;
    // Stops background work before the instance is released (hot swap).
    virtual void stop() = 0;
    virtual Status status() = 0;
    virtual bool players(std::vector<Player>&, std::string& error) = 0;
    virtual bool browse(const std::string& source, const std::string& search,
                        unsigned offset, unsigned limit, LibraryPage&, std::string& error) = 0;
    virtual bool test_connection(std::string& error) = 0;
    // Parent-only canonical metadata validation; never plays anything.
    virtual bool validate_tile(Tile&, std::string& error) = 0;
    virtual bool play_tile(const std::string& id, std::string& error) = 0;
    virtual bool pause(std::string& error) = 0;
    virtual bool resume(std::string& error) = 0;
    // Output volume (speaker or group); group handling is the adapter's job.
    virtual bool volume(unsigned value, std::string& error, const std::string& expected_output) = 0;
    virtual bool child_volume(unsigned percent, std::string& error, const std::string& expected_output) = 0;
    // Bounded JPEG/PNG bytes for a tile image previously returned by this backend.
    virtual bool artwork(const Tile&, std::vector<uint8_t>& bytes, std::string& error) = 0;
    virtual bool discover(std::vector<DiscoveredDevice>& devices, std::string& error) {
        (void)devices;
        error = "Discovery is not supported by this backend";
        return false;
    }
};

struct BackendInfo {
    BackendOption option;
    std::unique_ptr<Backend> (*create)();
    // True when the configuration has enough connection data to start.
    bool (*ready)(const Config&);
    // True when two configurations use the same connection (no reconnect needed).
    bool (*same_connection)(const Config&, const Config&);
    // Backend-specific rules for a saved change, e.g. server changes with a curated shelf.
    bool (*validate_change)(const Config& before, const Config& after, std::string& error);
};

const std::vector<BackendInfo>& backend_registry();
const BackendInfo* find_backend(const std::string& id);

} // namespace sonokids
