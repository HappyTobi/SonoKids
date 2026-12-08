#pragma once

#include "sonokids/model.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace sonokids::update_policy {

constexpr const char* board_id = "esp32-4848s040c";
constexpr size_t manifest_limit = 512;
constexpr const char* default_release_repo = "HappyTobi/SonoKids";

std::string release_repo(const Config& config);

struct Manifest {
    std::string version;
    std::string asset;
    std::string sha256;
    size_t size = 0;
};

bool valid_repo(const std::string& repo);
bool allowed_https_url(const std::string& url);
bool idle(const Status& status);
bool stable_version(const std::string& version);
bool image_identity(const char* version, size_t version_capacity,
                    const char* project, size_t project_capacity,
                    const std::string& expected_version);
// Call only after verifying the signature over the exact, unmodified manifest bytes.
bool parse_manifest(const std::string& bytes, const std::string& current_version,
                    size_t slot_size, Manifest& manifest, std::string& error,
                    bool allow_current = false);

struct Stream {
    std::function<int(uint8_t*, size_t)> read;
    std::function<bool()> ready;
    std::function<bool(const uint8_t*, size_t)> write;
};

// Stops before the next write on cancellation/state loss. The caller must abort its OTA handle.
bool copy_image(size_t expected_size, const Stream& stream, std::string& error);

} // namespace sonokids::update_policy
