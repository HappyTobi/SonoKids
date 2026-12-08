#include "sonokids/update_policy.hpp"

#include <array>
#include <cstring>
#include <limits>

namespace sonokids::update_policy {
namespace {
bool number(const std::string& text, uint32_t& result) {
    if (text.empty() || (text.size() > 1 && text[0] == '0')) return false;
    result = 0;
    for (char c : text) {
        if (c < '0' || c > '9' || result > (UINT32_MAX - unsigned(c - '0')) / 10) return false;
        result = result * 10 + unsigned(c - '0');
    }
    return true;
}

bool version_parts(const std::string& text, std::array<uint32_t, 3>& result) {
    size_t start = 0;
    for (size_t i = 0; i < 3; ++i) {
        size_t end = text.find('.', start);
        if ((i < 2 && end == std::string::npos) || (i == 2 && end != std::string::npos)) return false;
        if (!number(text.substr(start, end == std::string::npos ? end : end - start), result[i])) return false;
        start = end + 1;
    }
    return true;
}
}

std::string release_repo(const Config& config) {
    return config.release_repo.empty() ? default_release_repo : config.release_repo;
}

bool valid_repo(const std::string& repo) {
    size_t slash = repo.find('/');
    if (slash == 0 || slash == std::string::npos || slash + 1 == repo.size() ||
        repo.find('/', slash + 1) != std::string::npos || repo.size() > 201) return false;
    for (char c : repo) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '/')) return false;
    }
    return repo.substr(0, slash) != "." && repo.substr(0, slash) != ".." &&
           repo.substr(slash + 1) != "." && repo.substr(slash + 1) != "..";
}

bool allowed_https_url(const std::string& url) {
    constexpr const char* prefix = "https://";
    if (url.compare(0, 8, prefix) != 0 || url.size() > 4096) return false;
    auto end = url.find_first_of("/?#", 8);
    auto host = url.substr(8, end == std::string::npos ? end : end - 8);
    if (host != "api.github.com" && host != "github.com" &&
        host != "release-assets.githubusercontent.com" && host != "objects.githubusercontent.com") return false;
    for (unsigned char c : url) if (c <= 32 || c >= 127 || c == '\\' || c == '#') return false;
    return true;
}

bool idle(const Status& status) {
    return status.connected && status.known_idle && !status.mutation_pending && !status.playing;
}

bool stable_version(const std::string& version) {
    std::array<uint32_t, 3> parts{};
    return version_parts(version, parts);
}

bool image_identity(const char* version, size_t version_capacity,
                    const char* project, size_t project_capacity,
                    const std::string& expected_version) {
    const auto* version_end = static_cast<const char*>(std::memchr(version, '\0', version_capacity));
    const auto* project_end = static_cast<const char*>(std::memchr(project, '\0', project_capacity));
    return version_end && project_end &&
        std::string(version, version_end) == expected_version &&
        std::string(project, project_end) == "sonokids";
}

bool parse_manifest(const std::string& bytes, const std::string& current_version,
                    size_t slot_size, Manifest& manifest, std::string& error, bool allow_current) {
    auto fail = [&](const char* reason) { error = reason; return false; };
    if (bytes.size() > manifest_limit || bytes.empty() || bytes.back() != '\n')
        return fail("invalid manifest length");
    std::array<std::string, 6> lines;
    size_t start = 0;
    for (auto& line : lines) {
        auto end = bytes.find('\n', start);
        if (end == std::string::npos) return fail("invalid manifest lines");
        line = bytes.substr(start, end - start);
        start = end + 1;
    }
    if (start != bytes.size() || lines[0] != "SONOKIDS-OTA-1" ||
        lines[1] != std::string("board=") + board_id ||
        lines[2].compare(0, 8, "version=") || lines[3].compare(0, 5, "size=") ||
        lines[4].compare(0, 7, "sha256=") || lines[5].compare(0, 6, "asset="))
        return fail("invalid manifest format or board");
    Manifest parsed;
    parsed.version = lines[2].substr(8);
    parsed.sha256 = lines[4].substr(7);
    parsed.asset = lines[5].substr(6);
    uint32_t size = 0;
    std::array<uint32_t, 3> old_version{}, new_version{};
    if (!version_parts(current_version, old_version) || !version_parts(parsed.version, new_version) ||
        new_version < old_version || (!allow_current && new_version == old_version))
        return fail("version is not a newer stable release");
    if (!number(lines[3].substr(5), size) || !size || size > slot_size)
        return fail("image exceeds OTA slot or has invalid size");
    parsed.size = size;
    if (parsed.asset != "sonokids-" + parsed.version + ".bin" || parsed.sha256.size() != 64)
        return fail("invalid image asset or digest");
    for (char c : parsed.sha256)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return fail("invalid digest");
    manifest = parsed;
    return true;
}

bool copy_image(size_t expected_size, const Stream& stream, std::string& error) {
    std::array<uint8_t, 4096> buffer{};
    size_t total = 0;
    while (true) {
        if (!stream.ready()) { error = "update cancelled or player not known idle"; return false; }
        int count = stream.read(buffer.data(), buffer.size());
        if (count < 0) { error = "image download interrupted"; return false; }
        if (count == 0) {
            if (total != expected_size) { error = "image truncated"; return false; }
            return true;
        }
        if (static_cast<size_t>(count) > buffer.size() ||
            static_cast<size_t>(count) > expected_size - total) {
            error = "image exceeds signed size"; return false;
        }
        if (!stream.ready()) { error = "update cancelled or player not known idle"; return false; }
        if (!stream.write(buffer.data(), static_cast<size_t>(count))) {
            error = "OTA flash write failed"; return false;
        }
        total += static_cast<size_t>(count);
    }
}
} // namespace sonokids::update_policy
