#include "storage.hpp"
#include "nvs.h"
#include "nvs_flash.h"
#include "mbedtls/platform_util.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <set>

namespace sonokids::parent_detail {
namespace {
std::mutex nvs_mutex;

struct Nvs {
    nvs_handle_t handle = 0;
    ~Nvs() { if (handle) nvs_close(handle); }
    bool open(std::string& error) {
        auto rc = nvs_flash_init();
        if (rc == ESP_OK) rc = nvs_open("sk_parent", NVS_READWRITE, &handle);
        if (rc != ESP_OK) { error = "Cannot open persistent settings (NVS initialization/storage error)"; return false; }
        return true;
    }
};

uint32_t crc32(const uint8_t* bytes, size_t n) {
    uint32_t crc = 0xffffffff;
    for (size_t i = 0; i < n; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}
void put32(std::vector<uint8_t>& data, uint32_t n) {
    for (unsigned i = 0; i < 4; ++i) data.push_back(static_cast<uint8_t>(n >> (8 * i)));
}
uint32_t get32(const uint8_t* data) {
    return uint32_t(data[0]) | (uint32_t(data[1]) << 8) | (uint32_t(data[2]) << 16) | (uint32_t(data[3]) << 24);
}
struct Wipe {
    std::vector<uint8_t>& bytes;
    ~Wipe() { if (!bytes.empty()) mbedtls_platform_zeroize(bytes.data(), bytes.size()); }
};
}

ReadResult read_record(const char* name, std::vector<uint8_t>& result, std::string& error) {
    std::lock_guard<std::mutex> guard(nvs_mutex);
    result.clear();
    Nvs nvs;
    if (!nvs.open(error)) return ReadResult::error;
    uint8_t active = 0;
    const auto key = std::string(name) + "_active";
    auto rc = nvs_get_u8(nvs.handle, key.c_str(), &active);
    if (rc == ESP_ERR_NVS_NOT_FOUND) { error.clear(); return ReadResult::missing; }
    if (rc != ESP_OK || active > 1) { error = "Invalid persistent record selector"; return ReadResult::error; }
    const auto slot = std::string(name) + (active ? "_b" : "_a");
    size_t size = 0;
    rc = nvs_get_blob(nvs.handle, slot.c_str(), nullptr, &size);
    if (rc != ESP_OK || size < 16 || size > 98304) { error = "Persistent record is missing or oversized"; return ReadResult::error; }
    std::vector<uint8_t> bytes(size);
    Wipe wipe{bytes};
    rc = nvs_get_blob(nvs.handle, slot.c_str(), bytes.data(), &size);
    if (rc != ESP_OK || std::memcmp(bytes.data(), "SKP1", 4) != 0 ||
        get32(bytes.data() + 4) != 1 || get32(bytes.data() + 8) != size - 16 ||
        get32(bytes.data() + 12) != crc32(bytes.data() + 16, size - 16)) {
        error = "Persistent record failed version/integrity validation";
        return ReadResult::error;
    }
    result.assign(bytes.begin() + 16, bytes.end());
    error.clear();
    return ReadResult::found;
}

bool write_record(const char* name, const uint8_t* payload, size_t size, std::string& error) {
    if (size > 98288) { error = "Persistent record is too large"; return false; }
    std::lock_guard<std::mutex> guard(nvs_mutex);
    Nvs nvs;
    if (!nvs.open(error)) return false;
    uint8_t active = 1;
    const auto key = std::string(name) + "_active";
    auto rc = nvs_get_u8(nvs.handle, key.c_str(), &active);
    if ((rc != ESP_OK && rc != ESP_ERR_NVS_NOT_FOUND) || active > 1) {
        error = "Cannot read persistent record selector"; return false;
    }
    const uint8_t next = 1 - active;
    const auto slot = std::string(name) + (next ? "_b" : "_a");
    std::vector<uint8_t> bytes{'S', 'K', 'P', '1'};
    Wipe wipe{bytes};
    put32(bytes, 1);
    put32(bytes, static_cast<uint32_t>(size));
    put32(bytes, crc32(payload, size));
    bytes.insert(bytes.end(), payload, payload + size);
    rc = nvs_set_blob(nvs.handle, slot.c_str(), bytes.data(), bytes.size());
    if (rc == ESP_OK) rc = nvs_commit(nvs.handle);
    // The durable selector is changed only after the entire inactive slot has
    // committed. A reset at any intermediate point leaves the previous record.
    if (rc == ESP_OK) rc = nvs_set_u8(nvs.handle, key.c_str(), next);
    if (rc == ESP_OK) rc = nvs_commit(nvs.handle);
    if (rc != ESP_OK) { error = "Cannot commit persistent record (storage full or unavailable)"; return false; }
    error.clear();
    return true;
}

ReadResult read_credential(Credential& out, std::string& error) {
    std::vector<uint8_t> bytes;
    Wipe wipe{bytes};
    auto result = read_record("auth", bytes, error);
    if (result != ReadResult::found) return result;
    if (bytes.size() != 72 || get32(bytes.data()) != 1 ||
        get32(bytes.data() + 4) != password_rounds) {
        error = "Unsupported or corrupt parent credential"; return ReadResult::error;
    }
    out.version = 1;
    out.rounds = password_rounds;
    std::copy_n(bytes.data() + 8, 32, out.salt.begin());
    std::copy_n(bytes.data() + 40, 32, out.hash.begin());
    return ReadResult::found;
}

bool write_credential(const Credential& credential, std::string& error) {
    std::vector<uint8_t> bytes;
    Wipe wipe{bytes};
    put32(bytes, credential.version);
    put32(bytes, credential.rounds);
    bytes.insert(bytes.end(), credential.salt.begin(), credential.salt.end());
    bytes.insert(bytes.end(), credential.hash.begin(), credential.hash.end());
    return write_record("auth", bytes.data(), bytes.size(), error);
}

Json parse_json(const std::string& text, std::string& error) {
    if (text.empty() || text.size() > max_body || text.find('\0') != std::string::npos ||
        text.find("\\u0000") != std::string::npos) {
        error = "Invalid JSON length"; return {};
    }
    // Reject excessive nesting before invoking the parser (bounded task stack).
    unsigned depth = 0;
    bool quoted = false, escaped = false;
    for (char c : text) {
        if (quoted) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') quoted = false;
        } else if (c == '"') quoted = true;
        else if (c == '{' || c == '[') { if (++depth > 8) { error = "JSON is nested too deeply"; return {}; } }
        else if (c == '}' || c == ']') { if (depth == 0) { error = "Invalid JSON"; return {}; } --depth; }
    }
    const char* end = nullptr;
    Json json(cJSON_ParseWithLengthOpts(text.c_str(), text.size() + 1, &end, true));
    if (!json || !cJSON_IsObject(json.get())) { error = "Expected a JSON object"; return {}; }
    error.clear();
    return json;
}

bool strict_object(const cJSON* object, const std::vector<std::string>& keys, std::string& error) {
    if (!cJSON_IsObject(object)) { error = "Expected a JSON object"; return false; }
    std::set<std::string> seen;
    for (auto* item = object->child; item; item = item->next) {
        if (!item->string || !seen.insert(item->string).second ||
            std::find(keys.begin(), keys.end(), item->string) == keys.end()) {
            error = "Unknown or duplicate JSON field"; return false;
        }
    }
    return true;
}

static bool string_field(const cJSON* object, const char* key, std::string& out, std::string& error) {
    const auto* field = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!field) return true;
    if (!cJSON_IsString(field) || !field->valuestring) { error = "Expected a string field"; return false; }
    out = field->valuestring;
    return true;
}

static bool parse_tiles(const cJSON* tiles, std::vector<Tile>& out, std::string& error) {
    if (!cJSON_IsArray(tiles) || cJSON_GetArraySize(tiles) > static_cast<int>(max_tiles)) {
        error = "tiles must be an array of at most 48 items"; return false;
    }
    const auto previous = std::move(out);
    out.clear();
    for (const auto* item = tiles->child; item; item = item->next) {
        if (!strict_object(item, {"id", "title", "uri", "media_type", "image", "custom_title"}, error)) return false;
        Tile tile;
        if (!string_field(item, "id", tile.id, error) ||
            !string_field(item, "title", tile.title, error) ||
            !string_field(item, "custom_title", tile.custom_title, error) ||
            !string_field(item, "uri", tile.uri, error) ||
            !string_field(item, "media_type", tile.media_type, error) ||
            !string_field(item, "image", tile.image, error)) return false;
        for (const auto& old : previous)
            if (old.id == tile.id && old.uri == tile.uri && old.media_type == tile.media_type) {
                if (!cJSON_GetObjectItemCaseSensitive(item, "image"))
                    tile.image = old.image;
                if (!cJSON_GetObjectItemCaseSensitive(item, "custom_title"))
                    tile.custom_title = old.custom_title;
                break;
            }
        out.push_back(std::move(tile));
    }
    return true;
}

bool config_patch(const cJSON* json, Config& config, std::string& error) {
    if (!strict_object(json, {"version", "wifi_ssid", "wifi_password", "ma_url", "ma_token", "ma_ca",
                            "output_id", "tiles", "auto_update", "release_repo", "display_rotation",
                            "max_volume", "display_brightness", "backend", "sonos_host"}, error)) return false;
    const auto* backend = cJSON_GetObjectItemCaseSensitive(json, "backend");
    if (backend) {
        if (!cJSON_IsString(backend) || !backend->valuestring || !valid_backend_id(backend->valuestring)) {
            error = "Music backend is invalid"; return false;
        }
        if (config.backend != backend->valuestring) {
            if (cJSON_GetObjectItemCaseSensitive(json, "tiles") || cJSON_GetObjectItemCaseSensitive(json, "output_id")) {
                error = "Change the music backend on its own, then choose its output and tiles"; return false;
            }
            switch_backend(config, backend->valuestring);
        }
    }
    const auto* version = cJSON_GetObjectItemCaseSensitive(json, "version");
    if (version && (!cJSON_IsNumber(version) ||
                    (version->valuedouble != 1 && version->valuedouble != 2 && version->valuedouble != 3 &&
                     version->valuedouble != config_version))) {
        error = "Unsupported configuration version"; return false;
    }
    const auto* rotation = cJSON_GetObjectItemCaseSensitive(json, "display_rotation");
    if (rotation) {
        if (!cJSON_IsNumber(rotation) || !std::isfinite(rotation->valuedouble) ||
            (rotation->valuedouble != 0 && rotation->valuedouble != 90 &&
             rotation->valuedouble != 180 && rotation->valuedouble != 270)) {
            error = "Display rotation must be 0, 90, 180 or 270 degrees"; return false;
        }
        config.display_rotation = static_cast<unsigned>(rotation->valuedouble);
    }
    const auto* maximum = cJSON_GetObjectItemCaseSensitive(json, "max_volume");
    if (maximum) {
        if (!cJSON_IsNumber(maximum) || !std::isfinite(maximum->valuedouble) ||
            maximum->valuedouble < 0 || maximum->valuedouble > 100 ||
            std::floor(maximum->valuedouble) != maximum->valuedouble) {
            error = "Maximum child speaker volume must be an integer between 0 and 100"; return false;
        }
        config.max_volume = static_cast<unsigned>(maximum->valuedouble);
    }
    const auto* brightness = cJSON_GetObjectItemCaseSensitive(json, "display_brightness");
    if (brightness) {
        if (!cJSON_IsNumber(brightness) || !std::isfinite(brightness->valuedouble) ||
            brightness->valuedouble < 5 || brightness->valuedouble > 100 ||
            std::floor(brightness->valuedouble) != brightness->valuedouble) {
            error = "Display brightness must be an integer between 5 and 100"; return false;
        }
        config.display_brightness = static_cast<unsigned>(brightness->valuedouble);
    }
    if (!string_field(json, "wifi_ssid", config.wifi_ssid, error) ||
        !string_field(json, "wifi_password", config.wifi_password, error) ||
        !string_field(json, "ma_url", config.ma_url, error) ||
        !string_field(json, "ma_token", config.ma_token, error) ||
        !string_field(json, "ma_ca", config.ma_ca, error) ||
        !string_field(json, "output_id", config.output_id, error) ||
        !string_field(json, "sonos_host", config.sonos_host, error) ||
        !string_field(json, "release_repo", config.release_repo, error)) return false;
    const auto* update = cJSON_GetObjectItemCaseSensitive(json, "auto_update");
    if (update) {
        if (!cJSON_IsBool(update)) { error = "auto_update must be a boolean"; return false; }
        config.auto_update = cJSON_IsTrue(update);
    }
    const auto* tiles = cJSON_GetObjectItemCaseSensitive(json, "tiles");
    if (tiles && !parse_tiles(tiles, config.tiles, error)) return false;
    config.version = config_version;
    return validate_config(config, error);
}

Json tile_json(const Tile& tile) {
    Json json(cJSON_CreateObject());
    if (!json) return {};
    if (!cJSON_AddStringToObject(json.get(), "id", tile.id.c_str()) ||
        !cJSON_AddStringToObject(json.get(), "title", tile.title.c_str()) ||
        !cJSON_AddStringToObject(json.get(), "custom_title", tile.custom_title.c_str()) ||
        !cJSON_AddStringToObject(json.get(), "uri", tile.uri.c_str()) ||
        !cJSON_AddStringToObject(json.get(), "media_type", tile.media_type.c_str())) return {};
    return json;
}

Json config_json(const Config& config, bool secrets) {
    Json json(cJSON_CreateObject());
    if (!json) return {};
    if (!cJSON_AddNumberToObject(json.get(), "version", config.version) ||
        !cJSON_AddNumberToObject(json.get(), "display_rotation", config.display_rotation) ||
        !cJSON_AddNumberToObject(json.get(), "max_volume", config.max_volume) ||
        !cJSON_AddNumberToObject(json.get(), "display_brightness", config.display_brightness) ||
        !cJSON_AddStringToObject(json.get(), "wifi_ssid", config.wifi_ssid.c_str()) ||
        !cJSON_AddStringToObject(json.get(), "ma_url", config.ma_url.c_str()) ||
        !cJSON_AddStringToObject(json.get(), "output_id", config.output_id.c_str()) ||
        !cJSON_AddBoolToObject(json.get(), "auto_update", config.auto_update) ||
        !cJSON_AddStringToObject(json.get(), "release_repo", config.release_repo.c_str())) return {};
    if (secrets) {
        if (!cJSON_AddStringToObject(json.get(), "wifi_password", config.wifi_password.c_str()) ||
            !cJSON_AddStringToObject(json.get(), "ma_token", config.ma_token.c_str()) ||
            !cJSON_AddStringToObject(json.get(), "ma_ca", config.ma_ca.c_str())) return {};
    } else {
        if (!cJSON_AddBoolToObject(json.get(), "has_wifi_password", !config.wifi_password.empty()) ||
            !cJSON_AddBoolToObject(json.get(), "has_ma_token", !config.ma_token.empty()) ||
            !cJSON_AddBoolToObject(json.get(), "has_ma_ca", !config.ma_ca.empty())) return {};
    }
    auto* tiles = cJSON_AddArrayToObject(json.get(), "tiles");
    for (const auto& tile : config.tiles) {
        auto item = tile_json(tile);
        if (secrets && item && !cJSON_AddStringToObject(item.get(), "image", tile.image.c_str())) return {};
        if (!item || !tiles || !cJSON_AddItemToArray(tiles, item.get())) return {};
        item.release();
    }
    return json;
}

} // namespace sonokids::parent_detail

namespace sonokids {

namespace {
using namespace parent_detail;

bool default_backend_state(const Config& config) {
    return config.backend == default_backend && config.sonos_host.empty() && config.profiles.empty();
}

// Rollback firmware only understands config4 in the Music Assistant layout, so
// config4 always holds the Music Assistant profile plus the common settings.
Config legacy_view(const Config& config) {
    Config view = config;
    const auto profile = profile_of(config, default_backend);
    view.output_id = profile.output_id;
    view.tiles = profile.tiles;
    view.backend = default_backend;
    view.profiles.clear();
    view.sonos_host.clear();
    return view;
}

Json backend_json(const Config& config) {
    Json json(cJSON_CreateObject());
    if (!json || !cJSON_AddNumberToObject(json.get(), "version", 1) ||
        !cJSON_AddStringToObject(json.get(), "backend", config.backend.c_str()) ||
        !cJSON_AddStringToObject(json.get(), "sonos_host", config.sonos_host.c_str())) return {};
    auto* profiles = cJSON_AddObjectToObject(json.get(), "profiles");
    if (!profiles) return {};
    std::map<std::string, Profile> all = config.profiles;
    all[config.backend] = {config.output_id, config.tiles};
    for (const auto& entry : all) {
        if (entry.first == default_backend) continue;
        auto* profile = cJSON_AddObjectToObject(profiles, entry.first.c_str());
        auto* tiles = profile ? cJSON_AddArrayToObject(profile, "tiles") : nullptr;
        if (!tiles || !cJSON_AddStringToObject(profile, "output_id", entry.second.output_id.c_str())) return {};
        for (const auto& tile : entry.second.tiles) {
            auto item = tile_json(tile);
            if (!item || !cJSON_AddStringToObject(item.get(), "image", tile.image.c_str()) ||
                !cJSON_AddItemToArray(tiles, item.get())) return {};
            item.release();
        }
    }
    return json;
}

bool apply_backend_record(const cJSON* json, Config& config, std::string& error) {
    if (!strict_object(json, {"version", "backend", "sonos_host", "profiles"}, error)) return false;
    const auto* version = cJSON_GetObjectItemCaseSensitive(json, "version");
    const auto* backend = cJSON_GetObjectItemCaseSensitive(json, "backend");
    const auto* host = cJSON_GetObjectItemCaseSensitive(json, "sonos_host");
    const auto* profiles = cJSON_GetObjectItemCaseSensitive(json, "profiles");
    if (!cJSON_IsNumber(version) || version->valuedouble != 1 || !cJSON_IsString(backend) ||
        !cJSON_IsString(host) || !cJSON_IsObject(profiles) || !valid_backend_id(backend->valuestring)) {
        error = "Stored backend settings are invalid"; return false;
    }
    config.sonos_host = host->valuestring;
    for (const auto* item = profiles->child; item; item = item->next) {
        if (!item->string || !valid_backend_id(item->string) || item->string == std::string(default_backend) ||
            !strict_object(item, {"output_id", "tiles"}, error)) {
            error = "Stored backend profile is invalid"; return false;
        }
        Profile profile;
        const auto* output = cJSON_GetObjectItemCaseSensitive(item, "output_id");
        const auto* tiles = cJSON_GetObjectItemCaseSensitive(item, "tiles");
        if (!cJSON_IsString(output) || !tiles || !parse_tiles(tiles, profile.tiles, error)) {
            error = "Stored backend profile is invalid"; return false;
        }
        profile.output_id = output->valuestring;
        config.profiles[item->string] = std::move(profile);
    }
    // config4 restored the Music Assistant profile as the active one.
    const std::string active = backend->valuestring;
    if (active != default_backend) {
        auto target = config.profiles.find(active);
        Profile selected = target == config.profiles.end() ? Profile{} : std::move(target->second);
        if (target != config.profiles.end()) config.profiles.erase(target);
        if (!config.output_id.empty() || !config.tiles.empty())
            config.profiles[default_backend] = {std::move(config.output_id), std::move(config.tiles)};
        config.output_id = std::move(selected.output_id);
        config.tiles = std::move(selected.tiles);
        config.backend = active;
    }
    for (auto it = config.profiles.begin(); it != config.profiles.end();)
        it = it->second.output_id.empty() && it->second.tiles.empty() ? config.profiles.erase(it) : std::next(it);
    return true;
}

bool encode(const Json& json, std::string& out, std::string& error) {
    char* encoded = json ? cJSON_PrintUnformatted(json.get()) : nullptr;
    if (!encoded) { error = "Insufficient memory to save settings"; return false; }
    out.assign(encoded);
    mbedtls_platform_zeroize(encoded, out.size());
    cJSON_free(encoded);
    return true;
}

bool apply_legacy(const cJSON* json, Config& config, std::string& error) {
    if (!json) { error = "Persistent configuration has no Music Assistant profile"; return false; }
    if (!config_patch(json, config, error)) return false;
    if (!cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(json, "version"))) {
        error = "Persistent configuration has no version"; return false;
    }
    if (cJSON_GetObjectItemCaseSensitive(json, "backend") ||
        cJSON_GetObjectItemCaseSensitive(json, "sonos_host")) {
        error = "Persistent configuration mixes backend settings into the Music Assistant profile"; return false;
    }
    return true;
}

Json combined_json(const Config& config) {
    Json json(cJSON_CreateObject());
    auto legacy = config_json(legacy_view(config), true);
    auto backends = backend_json(config);
    if (!json || !legacy || !backends ||
        !cJSON_AddItemToObject(json.get(), "music_assistant", legacy.get())) return {};
    legacy.release();
    if (!cJSON_AddItemToObject(json.get(), "backends", backends.get())) return {};
    backends.release();
    return json;
}

Json decode(std::vector<uint8_t>& bytes, std::string& error) {
    std::string text(bytes.begin(), bytes.end());
    if (!bytes.empty()) mbedtls_platform_zeroize(bytes.data(), bytes.size());
    bytes.clear();
    auto json = parse_json(text, error);
    mbedtls_platform_zeroize(text.data(), text.size());
    return json;
}
} // namespace

bool Settings::load(Config& config, std::string& error) {
    std::vector<uint8_t> bytes;
    Config candidate;
    auto result = read_record("config5", bytes, error);
    if (result == ReadResult::error) return false;
    if (result == ReadResult::found) {
        const auto json = decode(bytes, error);
        if (!json || !strict_object(json.get(), {"music_assistant", "backends"}, error) ||
            !apply_legacy(cJSON_GetObjectItemCaseSensitive(json.get(), "music_assistant"), candidate, error) ||
            !apply_backend_record(cJSON_GetObjectItemCaseSensitive(json.get(), "backends"), candidate, error) ||
            !validate_config(candidate, error)) return false;
        config = std::move(candidate);
        error.clear();
        return true;
    }
    result = read_record("config4", bytes, error);
    // Keep prior records untouched so rollback firmware can still load its settings.
    if (result == ReadResult::missing) result = read_record("config3", bytes, error);
    if (result == ReadResult::missing) result = read_record("config2", bytes, error);
    if (result == ReadResult::missing) result = read_record("config", bytes, error);
    if (result == ReadResult::missing) { error = "Not configured"; return false; }
    if (result != ReadResult::found) return false;
    const auto json = decode(bytes, error);
    if (!json || !apply_legacy(json.get(), candidate, error)) return false;
    result = read_record("backend1", bytes, error);
    if (result == ReadResult::error) return false; // Fail closed; never guess the active backend.
    if (result == ReadResult::found) {
        std::string record(bytes.begin(), bytes.end());
        auto stored = parse_json(record, error);
        if (!stored || !apply_backend_record(stored.get(), candidate, error) ||
            !validate_config(candidate, error)) return false;
    }
    config = std::move(candidate);
    error.clear();
    return true;
}

bool Settings::save(const Config& config, std::string& error) {
    if (!validate_config(config, error)) return false;
    std::vector<uint8_t> existing;
    Wipe wipe{existing};
    const auto combined = read_record("config5", existing, error);
    if (combined == ReadResult::error) return false;
    bool use_combined = combined == ReadResult::found || !default_backend_state(config);
    if (!use_combined) {
        const auto split = read_record("backend1", existing, error);
        if (split == ReadResult::error) return false;
        use_combined = split == ReadResult::found;
    }
    // Both profiles share one selector. Leave config4 untouched after migration for older firmware.
    std::string payload;
    if (!encode(use_combined ? combined_json(config) : config_json(legacy_view(config), true),
                payload, error)) return false;
    bool ok = payload.size() <= max_body;
    if (!ok) error = "Combined configuration is too large";
    else if (!use_combined || combined != ReadResult::found || existing.size() != payload.size() ||
             std::memcmp(existing.data(), payload.data(), payload.size()) != 0)
        ok = write_record(use_combined ? "config5" : "config4",
                          reinterpret_cast<const uint8_t*>(payload.data()), payload.size(), error);
    mbedtls_platform_zeroize(payload.data(), payload.size());
    return ok;
}

} // namespace sonokids
